// Super Sampled PS2 (ours; "Replay picture: Film 448p / Film 720p" in a replay's Select list): a
// replay played in real time, each frame on screen the mean of several renders as the video export
// builds its frames (screen_race_export.cpp), at the chosen size (448p: GT3's 640 x 448; 720p:
// 960 x 720; both shown 4:3): across a 360 degree shutter (all the time since the last frame
// shown) for motion blur, each nudged by its own fraction of a pixel (anti-aliasing) and through
// its own point of the replay's lens where GT3 draws its depth of field (the post pass's off
// meanwhile), the car's reflection map built every kSsReflectEvery renders. The app's frames are
// held to about 30 a second and each frame draws renders until its slot is nearly over
// (ss_begin_frame, ss_render: as many as fit, for the smoothest motion blur), spread over the
// whole shutter; only the last shows the mean. The sound and the music go on as they are; the game
// area is 4:3 meanwhile (App::set_aspect_override: the HUD, menus and touch controls round the
// picture). Replays only (after a race, the Replay Theater's; never a demonstration, the attract
// demo, a preview or a live race); kept as [video] super_sampled_ps2, off by default.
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
    if (ss_) ss_->slot_ns = SDL_GetTicksNS(); // (this frame's slot: its renders end before the next)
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
    if (active && ss_) ss_->restart();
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
        ss_->restart();
        if (view_) view_->release_picture_targets(); // (the last size's)
    }
    LOG_INFO("Super Sampled PS2: %s", size < 0 ? "off" : kSsSizes[size].name);
    ss_sync(app); // (its holds now, not at the next update)
}

// The frame's renders: from the last frame's time on screen to this one's (a 360 degree shutter:
// all of it), as many as fit before the frame's slot (1 / 30 s, or the refresh fraction
// App::set_frame_cap chose) ends, less a margin (ss_render), at least kSsMinSamples. Frames that
// come late (past their slot, on average) keep more of the slot's end free from then on; frames
// on time give it back over a second or two. A hitch (a frame past two slots: a screenshot, a
// load) counts for nothing.
int RaceScreen::ss_begin_frame(App& app) {
    SuperSampled& s = *ss_;
    const u64 now = SDL_GetTicksNS();
    const double rate = app.frame_rate_cap() > 0 ? app.frame_rate_cap() : kSsFps;
    const double slot = 1000.0 / rate;
    if (s.last_frame_ns) {
        const double ms = double(now - s.last_frame_ns) / 1e6;
        // A frame past two slots is a hitch, not a GPU behind: left out. Others count at most a
        // third of a slot late, so one bad frame moves the average a little, not for seconds.
        if (ms <= 2 * slot) {
            s.late += (std::min(std::max(0.0, ms - slot), slot / 3) - s.late) * 0.15; // (about the last ten frames)
            if (s.late > 1.0) s.margin_ms = std::min(s.margin_ms + 0.5, 20.0);
            else s.margin_ms = std::max(s.margin_ms - 0.25, 2.0); // (back from the most in about 2 s)
        }
    }
    s.last_frame_ns = now;
    const u64 slot_start = s.slot_ns && s.slot_ns <= now ? s.slot_ns : now;
    s.deadline_ns = slot_start + u64((slot - s.margin_ms) * 1e6);
    s.index = 0;
    s.placed = 0;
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
    return kSsMaxSamples;
}

bool RaceScreen::ss_more(double render_ms) {
    SuperSampled& s = *ss_;
    s.render_ms = s.render_ms > 0 ? s.render_ms + (render_ms - s.render_ms) * 0.2 : render_ms;
    return !s.last;
}

// The next render: its stretch of the shutter what is left of it shared among this render and
// those still expected (the time left to the deadline over a render's averaged time), in time
// order, the render at its stretch's middle; the frame's last takes all that is left, so the
// renders cover the whole shutter however many there are and wherever their time went (the first
// render's wait for the GPU, the reflection maps). Its pixel and lens points are photo_sample's
// sequence (even however many there are). It is the frame's last (and shows the mean) when another
// would not fit before the deadline, or at kSsMaxSamples.
RaceScreen::PhotoRender RaceScreen::ss_render() {
    using A = render::DrawOptions::Accumulate;
    SuperSampled& s = *ss_;
    const int j = s.index++;
    if (j >= kSsMaxSamples) return {A::Show, {}};
    const double now = double(SDL_GetTicksNS());
    const double left_ms = (double(s.deadline_ns) - now) / 1e6;
    const bool another = left_ms > 2 * s.render_ms;
    s.last = j + 1 >= kSsMaxSamples || (j + 1 >= kSsMinSamples && !another);
    // The frame's renders as now expected: this one, then one for each render's time left less the
    // last's room (ss_render's own test, `another`), at least kSsMinSamples.
    int count = j + 1;
    if (!s.last) {
        const double more = s.render_ms > 0 ? std::floor(left_ms / s.render_ms - 1) : kSsMaxSamples;
        count = std::clamp(j + 1 + int(std::clamp(more, 1.0, double(kSsMaxSamples))), std::max(j + 2, kSsMinSamples), kSsMaxSamples);
    }
    const double width = (1.0 - s.placed) / double(count - j);
    const double f = s.placed + 0.5 * width;
    s.placed += width;
    const float open = s.end - s.span;
    race::PhotoSample p = race::photo_sample(j, kSsMaxSamples, {open, s.end});
    p.t = open + s.span * float(f);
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
