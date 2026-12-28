// Video export (ours; the shared app/video_export.h): from a replay's Select list, first the setup panel with the replay
// paused (its choices kept in [video_export]; under it the pause screen's song panel, L1 / R1 or a tap on its halves picking
// the song the recording starts with), then the replay played again from its start, a tick an update while each tick's
// renders are drawn, each render built the way photo mode builds a photo (screen_race_photo.cpp) at its own time between the
// tick before and this one (the cars from race::PhotoHistory, the replay's camera between the two ticks' placements,
// race::photo_view_between, except across a cut, photo_camera_cut), nudged by its own fraction of a pixel, into View3D's
// running mean (DrawOptions::accumulate) at the video's own size; where GT3 draws the replay's depth of field, each render
// goes through a point of the course's aperture (apply_replay_lens). Vsync and the frame limit are off meanwhile
// (App::set_unpaced), the sound captured on the export's clock (AudioEngine::begin_capture). The frames go to
// videos/gt3r-video-<date>-<time>.mp4 (or PNG frames with audio.wav and a README.txt holding the ffmpeg command) in the save
// folder chosen in the settings ([saves] folder, App::save_folder). The screen shows the frame building, with the progress
// panel; Circle, Start or a tap on the panel stops it, keeping the frames written. The HUD is not drawn; the wheels' spin blur
// is off and the dynamic resolution holds its scale.
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"

namespace gt3r::race_screen {

UiRect RaceScreen::ExportHost::draw_song(Ui& ui, float y) {
    r.draw_song(ui, true, y, true);
    const SongPanel& sp = r.song_panel_;
    return {sp.x, sp.y, sp.w, sp.h};
}

void RaceScreen::ExportHost::settings_changed(const VideoExportSettings& s) {
    s.save(app.config());
    app.save_config();
}

VideoExportSettings RaceScreen::export_defaults() {
    VideoExportSettings d; // (1080p 16:9 at 30 fps, a 180 degree shutter, 16 samples, 4 reflections, sound and music)
    return d;
}

void RaceScreen::open_export_setup(App& app) {
    if (!photo_allowed() || !replaying_) return; // (replays only: a live race's photo mode has no replay to play again)
#if GT3R_XR
    if (vr_stereo(app, false)) {
        toast("Video export is not available in VR");
        return;
    }
#endif
    close_photo();
    menu_pointer_.take(); // (the click that chose it)
    export_setup_ = std::make_unique<VideoExportSetup>();
    export_setup_->open(VideoExportSettings::load(app.config(), export_defaults()));
    if (view_) view_->reset_accumulation();
}

void RaceScreen::update_export_setup(App& app, double dt) {
    ExportHost host(*this, app);
    const std::vector<PointerInput::Action> pointer = menu_pointer_.take();
    switch (export_setup_->update(host, app.menu(), pointer, dt)) {
    case VideoExportSetup::Result::Record: start_video_export(app); break;
    case VideoExportSetup::Result::Back: export_setup_.reset(); break; // (back to Select's list)
    case VideoExportSetup::Result::None: break;
    }
}

void RaceScreen::render_export_setup(Ui& ui) {
    ExportHost host(*this, *app_);
    export_setup_->render(host, ui, u64(replay_.ticks()), 1.0 / step_.step());
}

void RaceScreen::start_video_export(App& app) {
    if (!photo_allowed() || !replaying_ || !export_setup_) return;
    const VideoExportSettings s = export_setup_->settings();
    export_setup_.reset();
    close_photo();
    pause_more_ = replay_opts_open_ = false;
    // The output first: when it cannot start, the replay stays where it was, paused.
    auto e = std::make_unique<ExportRun>();
    VideoExport::Start st;
    st.folder = app.save_folder(); // (as the replays are: by default the user data folder; on Android maybe a picked folder)
    st.prefix = "gt3r";
    st.title = "GT3 Revisited";
    st.settings = s;
    st.tick_hz = 1.0 / step_.step();
    st.ticks = replay_.ticks();
    if (!e->run.start(st)) {
        toast(e->run.error());
        return;
    }
    if (!e->run.error().empty()) toast(e->run.error()); // (no MP4 encoder: PNG frames)
    // The song shown under the setup panel (chosen there with L1 / R1, as on the pause screen) is the one the recording
    // starts with, from its start; its markers then time the replay's music cuts. (None: the playlist's next, as a replay
    // plays.)
    const std::optional<std::string> song = music_.now_playing(app.audio()) ? music_.current_song() : std::nullopt;
    music_.stop(app.audio());
    if (song) music_.play_first(*song);
    start_playback(Replay(replay_)); // (from the replay's start)
    if (!replaying_) { // (it could not be played again: no video)
        toast(e->run.discard());
        return;
    }
    paused_ = false;
    e->prev = e->pose = camera_.pose();
    silence(app);
    step_.reset();
    if (view_) view_->reset_accumulation();
    app.hold_render_scale(true);
    app.set_unpaced(true); // (no vsync or frame limit: the renders as fast as they draw)
    // The sound on the export's clock: the device silent, each tick's mix captured after it; the music too, so its markers
    // (the replay cameras' cuts) fall where they do in playback.
    app.audio().begin_capture();
    menu_pointer_.take();
    export_ = std::move(e);
}

void RaceScreen::finish_video_export(App& app, bool stopped) {
    if (!export_) return;
    toast(export_->run.finish(stopped));
    export_.reset();
    if (view_) view_->release_picture_targets(); // (the frames' size, maybe 4K: off the GPU; the next draw makes the screen's)
    app.audio().end_capture();
    app.hold_render_scale(false);
    app.set_unpaced(false);
    if (view_) view_->reset_accumulation();
    step_.reset();
}

// Circle, Start or a tap on the progress panel stops it; the replay's end (its last frame written) finishes it.
bool RaceScreen::update_export(App& app) {
    VideoExport& e = export_->run;
    if (e.failed() || e.finished()) {
        finish_video_export(app, false);
        return false;
    }
    const std::vector<PointerInput::Action> pointer = menu_pointer_.take();
    if (e.stop_asked(app.menu(), pointer) || paused_ || !replaying_) {
        finish_video_export(app, true);
        return false;
    }
    return true;
}

std::optional<RaceScreen::PhotoRender> RaceScreen::export_render() {
    if (!export_ || !view_) return std::nullopt;
    const std::optional<VideoExport::Render> r = export_->run.next();
    export_->render = r.value_or(VideoExport::Render{}); // (none: export_drawn has nothing to do)
    if (!r) return std::nullopt;
    if (r->reset_first) view_->reset_accumulation();
    return PhotoRender{r->mode, r->sample};
}

void RaceScreen::export_drawn(App& app) {
    ExportRun& e = *export_;
    const VideoExport::Render& r = e.render;
    e.run.rendered(r, e.cube_ok);
    if (r.ends_frame) { // the frame is built: to the writer
        std::vector<u32> px;
        int w = 0, h = 0;
        if (!view_ || !view_->read_picture(px, w, h)) e.run.fail();
        else e.run.push_frame(std::move(px), w, h);
    }
    if (r.wait_gpu && app.gpu()) SDL_WaitForGPUIdle(app.gpu()->device()); // (VideoExport::kQueued)
}

bool RaceScreen::export_env_cube() {
    ExportRun& e = *export_;
    if (!e.render.env && e.cube_ok) return true;
    // The map at its group's time (its cars there).
    const float t = e.render.env_t;
    const sim::VehicleState keep = render_state_;
    const std::optional<float> keep_t = photo_time_;
    render_state_ = photo_car_at(0, t), photo_time_ = t;
    e.cube_ok = update_env_cube();
    render_state_ = keep, photo_time_ = keep_t;
    return e.cube_ok;
}

void RaceScreen::begin_export_render(const race::PhotoSample& sample) {
    ExportRun& e = *export_;
    const float t = sample.t;
    e.state = render_state_, e.pose = camera_.pose();
    photo_time_ = t;
    alpha_at_ = std::clamp(t + 1.0f, 0.0f, 1.0f);
    render_state_ = photo_car_at(0, t);
    // The camera between the tick before's placement and this one's, unless it cut.
    if (!race::photo_camera_cut(e.prev.eye, e.prev.view, e.pose.eye, e.pose.view)) {
        const float f = std::clamp(1.0f + t, 0.0f, 1.0f);
        const race::PhotoView v = race::photo_view_between(e.prev.eye, e.prev.view, e.pose.eye, e.pose.view, f);
        camera_.set_pose({v.eye, v.view, e.prev.fovy + (e.pose.fovy - e.prev.fovy) * f});
    }
    apply_replay_lens(sample);
}

// The replay's depth of field, by its own rules but through the lens (the post pass's is off meanwhile:
// apply_depth_of_field): where GT3 draws it, this render through its point of the course's aperture (Env0's f-number and
// film; the focal length from this shot's zoom), narrowed so that the background blurs no more than the replay's does
// (race::replay_dof_lens_radius), the plane at the camera's focus (no nearer than Env0's) kept in place by the projection's
// shear. (The video export's renders and Super Sampled PS2's.)
void RaceScreen::apply_replay_lens(const race::PhotoSample& sample) {
    if (!replay_dof_on() || (sample.lens_x == 0 && sample.lens_y == 0)) return;
    const SunParams& env = sun_.params();
    const float aspect = frame_rect_.w > 0 && frame_rect_.h > 0 ? frame_rect_.w / frame_rect_.h : 16.0f / 9.0f;
    const float proj_y = camera_.projection(aspect).at(1, 1);
    const float focus = std::max(camera_.focus(), env.dof_min_focus);
    const float r = race::replay_dof_lens_radius(env.dof_focal_mm, env.dof_f_number, proj_y, focus);
    const CameraRig::Pose p = camera_.pose();
    const race::PhotoLens lens = race::photo_lens(p.eye, p.view, sample.lens_x * r, sample.lens_y * r, focus);
    camera_.set_pose({lens.eye, lens.view, p.fovy});
    photo_shear_ = lens.shear;
}

void RaceScreen::end_tick_render(const CameraRig::Pose& pose, const sim::VehicleState& state) {
    camera_.set_pose(pose);
    render_state_ = state;
    photo_time_.reset(), alpha_at_.reset();
    photo_shear_ = {};
}

void RaceScreen::render_export(App& app, Ui& ui) { export_->run.render_panel(ui, app.touch_ui()); }

} // namespace gt3r::race_screen
