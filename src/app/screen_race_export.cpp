// Video export (ours): from a replay's Select list, first a setup menu with the replay paused
// (Output MP4 / PNG frames, frame rate 30 / 60, size 448p to 4K, aspect 4:3 / 16:9, shutter angle
// 45, 90, 180, 270 or 360 degrees, Samples 16 / 32 / 64, Reflections 4 / 8 / 16 a frame, Sound,
// Music, Record; the choices kept in [video_export]; under it the pause screen's song panel, L1 /
// R1 or a tap on its halves picking the song the recording starts with), then the replay played
// again from its start, a frame every tick (60 fps) or two (30), each frame built the way photo
// mode builds a photo (screen_race_photo.cpp): `samples` renders, each at its own time while the
// shutter is open (the angle's share of the frame) and nudged by its own fraction of a pixel, into
// View3D's running mean (DrawOptions::accumulate), at the video's own size (its fixed size). An
// app frame draws several of them (export_batch: as many as keep it near kExportFrameMs). The
// car's reflection map is built `reflections` times a frame, each for a group of renders at the
// middle of its stretch of the shutter (export_env_cube). Vsync and the frame limit are off
// meanwhile (App::set_unpaced). The cars come from race::PhotoHistory as photo mode's do; the
// replay's camera is placed between the last two frames' placements (race::photo_view_between),
// except across a cut (photo_camera_cut); where GT3 draws the replay's depth of field, each render
// goes through a point of the course's aperture (begin_export_render). The replay waits while a
// frame is built, then steps its ticks one update a tick, its camera director, smoke and timers
// with it, so an export never depends on how fast it renders.
//
// Each finished frame is read back (View3D::read_picture) and handed to the writer: an Mp4Writer
// on Windows, Android and macOS (videos/gt3r-video-<date>-<time>.mp4, H.264 or HEVC with AAC sound,
// formats/mp4_writer.h), else, or when no encoder starts, a PngStreamWriter (PNG pictures one
// after another in segment files under videos/gt3r-video-<date>-<time>/, with audio.wav and a
// README.txt holding the ffmpeg command), in the save folder chosen in the settings ([saves]
// folder, App::save_folder). The sound is captured on the export's clock, a tick at a time
// (AudioEngine::begin_capture, export_tick_sound). The screen shows the frame building, with a
// panel: progress, frames, time remaining, and Circle (or Start) to cancel, which keeps the frames
// written (an MP4 is still finished: a playable video). The HUD is not drawn; the wheels' spin
// blur is off and the dynamic resolution holds its scale.
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"
#include "base/file.h"

namespace gt3r::race_screen {

namespace {

std::string clock_text(double seconds) {
    const long s = long(std::max(0.0, seconds) + 0.5);
    char b[32];
    if (s >= 3600) std::snprintf(b, sizeof b, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
    else std::snprintf(b, sizeof b, "%ld:%02ld", s / 60, s % 60);
    return b;
}

constexpr int kExportHeights[] = {448, 720, 1080, 2160}; // (448: GT3's own lines)
constexpr int kShutterChoices[] = {45, 90, 180, 270, 360}; // degrees

const char* size_name(int height) {
    switch (height) {
    case 448: return "448p";
    case 720: return "720p";
    case 1080: return "1080p";
    default: return "4K";
    }
}

// The setup menu's panel (render_export_setup, export_setup_pointer): its rows kRowStep apart.
constexpr float kSetupW = 300, kRowStep = 17, kRowTop = 30, kValueX = 110;
constexpr int kSetupRows = 11; // (RaceScreen::kExportSetupRows)
float setup_top(float H) { return std::max(10.0f, H / 2 - (kRowTop + kRowStep * kSetupRows + 34) / 2); }

constexpr int kSampleChoices[] = {16, 32, 64};
constexpr int kReflectionChoices[] = {4, 8, 16};

template <class T, size_t N>
int index_of(const T (&list)[N], T v) {
    const auto it = std::find(std::begin(list), std::end(list), v);
    return it == std::end(list) ? -1 : int(it - std::begin(list));
}

// The frames an export writes: the replay's start, then one after every ticks_per_frame ticks,
// the last with the replay at its end (a step that runs past the end stops there).
u32 export_frames(u32 ticks, int ticks_per_frame) { return (ticks + u32(ticks_per_frame) - 1) / u32(ticks_per_frame) + 1; }

} // namespace

int RaceScreen::ExportSettings::width() const {
    const int w = int(std::lround(double(height) * (wide ? 16.0 : 4.0) / (wide ? 9.0 : 3.0)));
    return (w + 1) & ~1;
}

void RaceScreen::open_export_setup(App& app) {
    if (!photo_allowed() || !replaying_) return; // (replays only: a live race's photo mode has no replay to play again)
#if GT3R_XR
    if (vr_stereo(app, false)) {
        toast("Video export is not available in VR");
        return;
    }
#endif
    if (!export_settings_loaded_) { // the last choices ([video_export])
        export_settings_loaded_ = true;
        const IniDocument& c = app.config();
        auto num = [&](const char* key, int def) {
            const auto v = c.get("video_export", key);
            return v ? std::atoi(v->c_str()) : def;
        };
        ExportSettings& s = export_settings_;
        s.mp4 = c.get("video_export", "output").value_or("mp4") != "png";
        s.fps = num("fps", 30) == 60 ? 60 : 30;
        s.height = num("height", 1080);
        if (s.height == 360) s.height = 448; // (360p, no longer offered: 448p)
        if (index_of(kExportHeights, s.height) < 0) s.height = 1080;
        s.wide = c.get("video_export", "aspect").value_or("16:9") != "4:3";
        // (A saved angle no longer offered, 0 or 135: the nearest that is, the smaller on a tie.)
        const int want = num("shutter", 180);
        s.shutter = kShutterChoices[0];
        for (int c : kShutterChoices)
            if (std::abs(c - want) < std::abs(s.shutter - want)) s.shutter = c;
        s.samples = num("samples", 16);
        if (index_of(kSampleChoices, s.samples) < 0) s.samples = 16;
        s.reflections = num("reflections", 4);
        if (index_of(kReflectionChoices, s.reflections) < 0) s.reflections = 4;
        s.sound = c.get("video_export", "sound").value_or("on") != "off";
        s.music = c.get("video_export", "music").value_or("on") != "off";
    }
    close_photo();
    pause_song_hold_ = {}; // (L1 / R1 repeat only after a press here)
    export_setup_ = int(kRowRecord);
    if (view_) view_->reset_accumulation();
}

void RaceScreen::step_export_setting(App& app, int row, int dir) {
    ExportSettings& s = export_settings_;
    auto step_in = [&](const auto& list, int v) {
        const int i = std::clamp(std::max(0, index_of(list, v)) + dir, 0, int(std::size(list)) - 1);
        return list[i];
    };
    switch (row) {
    case kRowOutput:
        if (!Mp4Writer::available()) {
            toast("MP4 is only on Windows, Android and Mac for now: PNG frames");
            return;
        }
        s.mp4 = !s.mp4;
        break;
    case kRowFps: s.fps = s.fps == 30 ? 60 : 30; break;
    case kRowSize: s.height = step_in(kExportHeights, s.height); break;
    case kRowAspect: s.wide = !s.wide; break;
    case kRowShutter: s.shutter = step_in(kShutterChoices, s.shutter); break;
    case kRowSamples: s.samples = step_in(kSampleChoices, s.samples); break;
    case kRowReflections: s.reflections = step_in(kReflectionChoices, s.reflections); break;
    case kRowSound: s.sound = !s.sound; break;
    case kRowMusic:
        if (!s.sound) return;
        s.music = !s.music;
        break;
    default: return;
    }
    IniDocument& c = app.config();
    c.set("video_export", "output", s.mp4 ? "mp4" : "png");
    c.set("video_export", "fps", std::to_string(s.fps));
    c.set("video_export", "height", std::to_string(s.height));
    c.set("video_export", "aspect", s.wide ? "16:9" : "4:3");
    c.set("video_export", "shutter", std::to_string(s.shutter));
    c.set("video_export", "samples", std::to_string(s.samples));
    c.set("video_export", "reflections", std::to_string(s.reflections));
    c.set("video_export", "sound", s.sound ? "on" : "off");
    c.set("video_export", "music", s.music ? "on" : "off");
    app.save_config();
}

// Taps (touch) and clicks: a row's left half steps its value down, its right half up; Record
// records, Back goes back to Select's list; the song panel's left half the previous song, its
// right half the next. A hover moves the cursor.
bool RaceScreen::export_setup_pointer(App& app) {
    using K = PointerInput::Action::Kind;
    const float W = app.ui().width(), H = app.ui().height();
    const float x = W / 2 - kSetupW / 2, y = setup_top(H);
    for (const PointerInput::Action& a : menu_pointer_.take()) {
        if (a.kind == K::Back) {
            export_setup_.reset();
            return true;
        }
        if (a.kind != K::Hover && a.kind != K::Click) continue;
        // The song panel under the menu: a tap on its Previous half or its Next half skips, as
        // L1 / R1 do.
        const SongPanel& sp = song_panel_;
        if (a.kind == K::Click && sp.w > 0 && a.y >= sp.y && a.y < sp.y + sp.h && a.x >= sp.x && a.x < sp.x + sp.w) {
            skip_song(app, a.x < sp.x + sp.w / 2 ? -1 : 1);
            continue;
        }
        if (a.x < x || a.x >= x + kSetupW) continue;
        const int row = int(std::floor((a.y - (y + kRowTop - 3)) / kRowStep));
        if (row < 0 || row >= kExportSetupRows) continue;
        export_setup_ = row;
        if (a.kind != K::Click) continue;
        if (row == kRowRecord) {
            start_video_export(app);
            return true;
        }
        if (row == kRowBack) {
            export_setup_.reset();
            return true;
        }
        step_export_setting(app, row, a.x < x + kValueX + (kSetupW - kValueX) / 2 ? -1 : 1);
    }
    return false;
}

void RaceScreen::update_export_setup(App& app, double dt) {
    if (export_setup_pointer(app) || !export_setup_) return;
    const MenuInput& m = app.menu();
    // The pause screen's song panel under the menu, with its L1 / R1 (held: they keep skipping):
    // the song it shows is the one the recording starts with (start_video_export).
    {
        const int pressed = m.pressed(PadButton::R1) ? 1 : m.pressed(PadButton::L1) ? -1 : 0;
        const int held = pressed ? pressed : m.held(PadButton::R1) ? 1 : m.held(PadButton::L1) ? -1 : 0;
        if (int dir = pause_song_hold_.update(pressed, held, dt)) skip_song(app, dir);
    }
    int& row = *export_setup_;
    if (m.pressed(PadButton::Circle) || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Select)) {
        export_setup_.reset(); // (back to Select's list)
        return;
    }
    if (const int v = m.vertical()) row = (row + (v > 0 ? 1 : -1) + kExportSetupRows) % kExportSetupRows;
    if (const int h = m.horizontal()) step_export_setting(app, row, h > 0 ? 1 : -1);
    if (m.pressed(PadButton::Cross) || m.pressed(PadButton::Start)) {
        if (row == kRowBack) export_setup_.reset();
        else if (row == kRowRecord) start_video_export(app);
        else step_export_setting(app, row, 1);
    }
}

void RaceScreen::render_export_setup(Ui& ui) {
    const float W = ui.width(), H = ui.height();
    const ExportSettings& s = export_settings_;
    const float x = W / 2 - kSetupW / 2, y = setup_top(H);
    const float ph = kRowTop + kRowStep * kExportSetupRows + 34;
    ui.fill(x, y, kSetupW, ph, Color{0, 0, 0, 190});
    ui.text(x + 10, y + 8, "VIDEO EXPORT", colors::kAccent);
    char fps[16], size[32], shutter[16], samples[16], reflections[24];
    std::snprintf(fps, sizeof fps, "%d fps", s.fps);
    std::snprintf(size, sizeof size, "%s  (%d x %d)", size_name(s.height), s.width(), s.height);
    std::snprintf(shutter, sizeof shutter, "%d deg", s.shutter);
    std::snprintf(samples, sizeof samples, "%d", s.samples);
    std::snprintf(reflections, sizeof reflections, "%d a frame", s.reflections);
    const std::string values[] = {s.use_mp4() ? "MP4" : "PNG frames", fps, size, s.wide ? "16:9" : "4:3", shutter, samples,
                                  reflections, s.sound ? "On" : "Off", !s.sound ? "-" : s.music ? "On" : "Off"};
    static constexpr const char* kNames[] = {"Output",  "Frame rate",  "Size",  "Aspect", "Shutter angle",
                                             "Samples", "Reflections", "Sound", "Music"};
    const int sel = export_setup_.value_or(0);
    for (int i = 0; i < kExportSetupRows; ++i) {
        const float ry = y + kRowTop + float(i) * kRowStep;
        if (i == sel) ui.fill(x + 4, ry - 3, kSetupW - 8, 15, colors::kHighlight);
        if (i < kRowRecord) {
            ui.text(x + 10, ry, kNames[i], colors::kText);
            ui.text(x + kValueX, ry, "< " + values[i] + " >", colors::kText);
        } else {
            const char* t = i == kRowRecord ? "RECORD" : "Back";
            ui.text(x + kSetupW / 2 - Ui::text_width(t) / 2, ry, t, i == kRowRecord ? colors::kAccent : colors::kText);
        }
    }
    // What it will make: the frames, and the video's length.
    const double tick_hz = 1.0 / step_.step();
    const int k = std::max(1, int(std::lround(tick_hz / s.fps)));
    const u32 frames = export_frames(replay_.ticks(), k);
    char info[96];
    std::snprintf(info, sizeof info, "%u frames, %s of video", frames, clock_text(double(frames) * k / tick_hz).c_str());
    ui.text(x + 10, y + ph - 30, info, colors::kText);
    const char* help = "{Cross} choose   {Circle} back";
    ui.text(x + 10, y + ph - 16, help, colors::kText);
    // The song the recording starts with (the pause screen's panel and its L1 / R1), under the menu.
    draw_song(ui, true, y + ph + 8, true);
}

void RaceScreen::start_video_export(App& app) {
    if (!photo_allowed() || !replaying_) return;
    export_setup_.reset();
    close_photo();
    pause_more_ = replay_opts_open_ = false;
    // The output first: when it cannot start, the replay stays where it was, paused.
    auto e = std::make_unique<VideoExport>();
    SDL_Time now = 0;
    SDL_DateTime t{};
    char name[48] = "gt3r-video";
    if (SDL_GetCurrentTime(&now) && SDL_TimeToDateTime(now, &t, true))
        std::snprintf(name, sizeof name, "gt3r-video-%04d%02d%02d-%02d%02d%02d", t.year, t.month, t.day, t.hour, t.minute,
                      t.second);
    // In the save folder chosen in the settings (by default the user data folder; on Android it
    // may be a picked document folder), as the replays are: videos/<name>.mp4, or the PNG frames
    // in videos/<name>/.
    const ExportSettings& s = export_settings_;
    const std::string videos = app.save_folder() + "videos";
    host_make_dir(videos); // (there already: fine)
    e->dir = videos + "/" + name;
    const double tick_hz0 = 1.0 / step_.step();
    const double fps0 = tick_hz0 / std::max(1, int(std::lround(tick_hz0 / s.fps)));
    if (s.use_mp4()) {
        const u32 w = u32(s.width()), h = u32(s.height);
        e->use_mp4 = e->mp4.start(e->dir + ".mp4", w, h, fps0, mp4_bitrate(w, h, fps0), s.sound);
        if (!e->use_mp4) {
            LOG_WARN("Video export: no MP4 (%s); PNG frames instead", e->mp4.error_text().c_str());
            toast("No MP4 encoder: recording PNG frames");
        }
    }
    if (!e->use_mp4 && !e->writer.start(e->dir)) {
        toast("Could not make the video folder");
        return;
    }
    if (!e->use_mp4 && s.sound && !e->wav.open(e->dir + "/audio.wav", Mp4Writer::kAudioRate, 2))
        LOG_WARN("Video export: no audio.wav");
    // The song shown under the setup menu (chosen there with L1 / R1, as on the pause screen) is
    // the one the recording starts with, from its start; its markers then time the replay's music
    // cuts. (None: the playlist's next, as a replay plays.)
    const std::optional<std::string> song = music_.now_playing(app.audio()) ? music_.current_song() : std::nullopt;
    music_.stop(app.audio());
    if (song) music_.play_first(*song);
    start_playback(Replay(replay_)); // (from the replay's start)
    if (!replaying_) return;
    paused_ = false;
    e->sound = s.sound, e->music = s.music;
    const double tick_hz = 1.0 / step_.step();
    e->ticks_per_frame = std::max(1, int(std::lround(tick_hz / s.fps)));
    e->fps = tick_hz / e->ticks_per_frame;
    e->total = export_frames(replay_.ticks(), e->ticks_per_frame);
    e->shutter_deg = s.shutter;
    e->shutter_ticks = float(s.shutter) / 360.0f * float(e->ticks_per_frame);
    e->width = s.width(), e->height = s.height;
    e->samples = s.samples;
    e->reflections = std::min(s.reflections, s.samples);
    e->start_ns = SDL_GetTicksNS();
    e->prev = camera_.pose();
    silence(app);
    step_.reset();
    if (view_) view_->reset_accumulation();
    app.hold_render_scale(true);
    app.set_unpaced(true); // (no vsync or frame limit: the renders as fast as they draw)
    // The sound on the export's clock: the device silent, each tick's mix captured after it; the
    // music too, so its markers (the replay cameras' cuts) fall where they do in playback.
    app.audio().begin_capture();
    export_ = std::move(e);
    LOG_INFO("Video export: %u frames at %.3f fps, %d x %d, %d degree shutter, %d samples, into %s%s", export_->total,
             export_->fps, export_->width, export_->height, export_->shutter_deg, export_->samples, export_->dir.c_str(),
             export_->use_mp4 ? ".mp4" : "/");
}

void RaceScreen::finish_video_export(App& app, bool cancelled) {
    if (!export_) return;
    VideoExport& e = *export_;
    bool failed = e.failed;
    u32 n = 0;
    if (e.use_mp4) { // (closed properly, a stopped one too: a playable video of its frames)
        e.mp4.finish();
        n = e.mp4.frames_written();
        if (e.mp4.error()) failed = true, LOG_WARN("Video export: %s", e.mp4.error_text().c_str());
    } else {
        e.writer.finish();
        e.wav.close();
        n = e.writer.frames_written();
        failed = failed || e.writer.error();
        // How to make a video of it (ffmpeg reads the segments one after another, as they are).
        std::string files;
        for (u32 i = 0; i < e.writer.files(); ++i) files += (i ? "|" : "") + PngStreamWriter::segment_name(i);
        char text[1024];
        std::snprintf(text, sizeof text,
                      "GT3 Revisited video export\n"
                      "%u frames at %.3f fps (%d replay tick%s each), %d x %d, %d renders each, %d degree shutter.\n"
                      "frames-NNN.pngs: PNG pictures one after another, %u in each file.\n\n"
                      "A video with ffmpeg:\n"
                      "ffmpeg -framerate %.3f -f image2pipe -c:v png -i \"concat:%s\"%s -c:v libx264 -pix_fmt yuv420p -crf 16%s "
                      "video.mp4\n",
                      n, e.fps, e.ticks_per_frame, e.ticks_per_frame == 1 ? "" : "s", e.width, e.height, e.samples,
                      e.shutter_deg, 600u, e.fps, files.c_str(), e.sound ? " -i audio.wav" : "",
                      e.sound ? " -c:a aac -b:a 192k -shortest" : "");
        write_host_file(e.dir + "/README.txt", ByteSpan(reinterpret_cast<const u8*>(text), std::strlen(text)));
    }
    LOG_INFO("Video export: %s, %u frames in %s%s", failed ? "failed" : cancelled ? "cancelled" : "done", n, e.dir.c_str(),
             e.use_mp4 ? ".mp4" : "/");
    char msg[96];
    std::snprintf(msg, sizeof msg, "%s: %u frames saved%s",
                  failed ? "Video export failed" : cancelled ? "Video export cancelled" : "Video exported", n,
                  e.use_mp4 ? " (MP4)" : "");
    toast(msg);
    export_.reset();
    if (view_) view_->release_picture_targets(); // (the frames' size, maybe 4K: off the GPU; the next draw makes the screen's)
    app.audio().end_capture();
    app.hold_render_scale(false);
    app.set_unpaced(false);
    if (view_) view_->reset_accumulation();
    step_.reset();
}

void RaceScreen::export_tick_sound(App& app) {
    VideoExport& e = *export_;
    // This tick's share of the sound at kAudioRate (800 frames at 60 Hz), from the tick count so
    // the sound never drifts from the frames.
    const double hz = 1.0 / step_.step(), rate = Mp4Writer::kAudioRate;
    const u64 a0 = u64(std::llround(double(e.ticks) * rate / hz)), a1 = u64(std::llround(double(e.ticks + 1) * rate / hz));
    ++e.ticks;
    std::vector<s16> pcm(size_t(a1 - a0) * 2);
    app.audio().capture(pcm.data(), size_t(a1 - a0), e.music); // (always: the music's clock)
    if (!e.sound) return;
    if (e.use_mp4) e.mp4.push_audio(std::move(pcm));
    else if (e.wav.is_open()) e.wav.write(pcm.data(), pcm.size());
}

bool RaceScreen::update_export(App& app) {
    const MenuInput& m = app.menu();
    if (export_->failed) {
        finish_video_export(app, false);
        return false;
    }
    if (export_->advance && player_.done()) { // the last frame is written: done (the replay's end follows)
        finish_video_export(app, false);
        return false;
    }
    if (m.pressed(PadButton::Circle) || m.pressed(PadButton::Start) || paused_ || !replaying_) {
        finish_video_export(app, true);
        return false;
    }
    if (!export_->advance) return false; // (the frame is still being built)
    export_->advance = false;
    export_->prev = camera_.pose(); // (the last frame's placement: the next renders start from it)
    if (view_) view_->reset_accumulation();
    step_.reset(); // (update() then steps exactly the frame's ticks)
    return true;
}

int RaceScreen::export_batch() {
    VideoExport& e = *export_;
    const u64 now = SDL_GetTicksNS();
    if (e.last_frame_ns) {
        const double ms = double(now - e.last_frame_ns) / 1e6; // (the last app frame, its present included)
        if (ms < kExportFrameMs) e.batch = std::min(e.batch * 2, e.samples);
        else if (ms > 2 * kExportFrameMs) e.batch = std::max(e.batch / 2, 1);
    }
    e.last_frame_ns = now;
    return e.batch;
}

RaceScreen::PhotoRender RaceScreen::export_render() {
    using A = render::DrawOptions::Accumulate;
    if (!export_ || !view_) return {};
    const int n = view_->accumulated();
    if (n >= export_->samples) return {A::Show, {}};
    // (In time order, earliest first: export_env_cube's groups each a stretch of the shutter.)
    const int i = race::photo_sample_in_time(n, export_->samples);
    return {A::Add, race::photo_sample(i, export_->samples, {-export_->shutter_ticks, 0})};
}

bool RaceScreen::export_env_cube() {
    VideoExport& e = *export_;
    const int j = view_ ? view_->accumulated() : 0; // (this render's place, before its draw)
    const int per = std::max(1, e.samples / std::max(e.reflections, 1));
    if (j % per != 0 && e.cube_ok) return true;
    // A new group: the map at the middle of the group's stretch of the shutter (its cars there).
    const int groups = (e.samples + per - 1) / per;
    const float t = -e.shutter_ticks + e.shutter_ticks * (float(j / per) + 0.5f) / float(groups);
    const sim::VehicleState keep = render_state_;
    const std::optional<float> keep_t = photo_time_;
    render_state_ = photo_car_at(0, t), photo_time_ = t;
    e.cube_ok = update_env_cube();
    render_state_ = keep, photo_time_ = keep_t;
    return e.cube_ok;
}

void RaceScreen::begin_export_render(const race::PhotoSample& sample) {
    VideoExport& e = *export_;
    const float t = sample.t;
    e.state = render_state_, e.pose = camera_.pose();
    photo_time_ = t;
    alpha_at_ = std::clamp(t + 1.0f, 0.0f, 1.0f);
    render_state_ = photo_car_at(0, t);
    // The camera between the last frame's placement (ticks_per_frame ticks back) and this one's (at
    // 0), unless it cut.
    if (!race::photo_camera_cut(e.prev.eye, e.prev.view, e.pose.eye, e.pose.view)) {
        const float f = std::clamp(1.0f + t / float(e.ticks_per_frame), 0.0f, 1.0f);
        const race::PhotoView v = race::photo_view_between(e.prev.eye, e.prev.view, e.pose.eye, e.pose.view, f);
        camera_.set_pose({v.eye, v.view, e.prev.fovy + (e.pose.fovy - e.prev.fovy) * f});
    }
    // The replay's depth of field, by its own rules but through the lens (the post pass's is off
    // meanwhile: apply_depth_of_field): where GT3 draws it, this render through its point of the
    // course's aperture (Env0's f-number and film; the focal length from this shot's zoom), the
    // plane at the camera's focus (no nearer than Env0's) kept in place by the projection's shear.
    if (replay_dof_on() && (sample.lens_x != 0 || sample.lens_y != 0)) {
        const SunParams& env = sun_.params();
        const float aspect = frame_rect_.w > 0 && frame_rect_.h > 0 ? frame_rect_.w / frame_rect_.h : 16.0f / 9.0f;
        const float proj_y = camera_.projection(aspect).at(1, 1);
        const float r = race::replay_dof_aperture_radius(env.dof_focal_mm, env.dof_f_number, proj_y);
        const float focus = std::max(camera_.focus(), env.dof_min_focus);
        const CameraRig::Pose p = camera_.pose();
        const race::PhotoLens lens = race::photo_lens(p.eye, p.view, sample.lens_x * r, sample.lens_y * r, focus);
        camera_.set_pose({lens.eye, lens.view, p.fovy});
        photo_shear_ = lens.shear;
    }
}

void RaceScreen::end_export_render() {
    VideoExport& e = *export_;
    camera_.set_pose(e.pose);
    render_state_ = e.state;
    photo_time_.reset(), alpha_at_.reset();
    photo_shear_ = {};
    if (view_ && view_->accumulated() >= e.samples && !e.advance) { // the frame is built: to the writer
        std::vector<u32> px;
        int w = 0, h = 0;
        const bool pushed = view_->read_picture(px, w, h) &&
                            (e.use_mp4 ? e.mp4.push(u32(w), u32(h), std::move(px)) : e.writer.push(u32(w), u32(h), std::move(px)));
        if (!pushed) {
            e.failed = true;
            return; // (update_export ends it: advance stays off, so finish from here)
        }
        ++e.done;
        e.advance = true;
    }
}

void RaceScreen::render_export(Ui& ui) {
    const VideoExport& e = *export_;
    const float W = ui.width(), H = ui.height();
    const float pw = std::min(360.0f, W - 40), ph = 74, x = W / 2 - pw / 2, y = H - ph - 16;
    ui.fill(x, y, pw, ph, Color{0, 0, 0, 180});
    ui.text(x + 10, y + 8, "VIDEO EXPORT", colors::kAccent);
    char what[64];
    std::snprintf(what, sizeof what, "%s %dx%d  %.0f fps  %d deg  x%d", e.use_mp4 ? "MP4" : "PNG", e.width, e.height, e.fps,
                  e.shutter_deg, e.samples);
    ui.text(x + 110, y + 8, what, colors::kText);
    const float frac = e.total ? std::min(1.0f, float(e.done) / float(e.total)) : 0.0f;
    char line[96];
    std::snprintf(line, sizeof line, "Frame %u / %u  (%.1f%%)", e.done, e.total, double(frac) * 100);
    ui.text(x + 10, y + 26, line, colors::kText);
    // Time left: the time per frame so far, over the frames left (after a few, to settle).
    std::string left = "Time remaining: estimating";
    const double elapsed = double(SDL_GetTicksNS() - e.start_ns) / 1e9;
    if (e.done >= 5) left = "Time remaining: " + clock_text(elapsed / e.done * double(e.total - std::min(e.total, e.done)));
    ui.text(x + 10, y + 42, left + "   (" + clock_text(elapsed) + " so far)", colors::kText);
    // The frame's renders, and the export's progress.
    const int n = view_ ? std::min(view_->accumulated(), e.samples) : 0;
    ui.fill(x + 10, y + ph - 14, pw - 20, 6, Color{60, 60, 60, 220});
    ui.fill(x + 10, y + ph - 14, (pw - 20) * frac, 6, colors::kAccent);
    ui.fill(x + 10, y + ph - 6, (pw - 20) * float(n) / float(e.samples), 2, colors::kText);
    const char* cancel = "{Circle} cancel";
    ui.text(x + pw - 10 - Ui::text_width(cancel), y + 8, cancel, colors::kText);
}

} // namespace gt3r::race_screen
