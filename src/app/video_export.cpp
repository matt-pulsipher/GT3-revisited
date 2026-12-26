// A replay's video export (ours): its settings, setup panel and recording (app/video_export.h).

#include "app/video_export.h"

#include "audio/audio_engine.h"
#include "base/config.h"
#include "base/file.h"
#include "base/log.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace gt3r {

namespace video_export {

namespace {
template <class T, size_t N>
int index_of(const T (&list)[N], T v) {
    const auto it = std::find(std::begin(list), std::end(list), v);
    return it == std::end(list) ? -1 : int(it - std::begin(list));
}
} // namespace

int saved_height(int height, int fallback) {
    if (height == 360) return 480;
    for (int h : kHeights)
        if (h == height) return h;
    return fallback;
}

int saved_shutter(int degrees) {
    int best = kShutterChoices[0];
    for (int c : kShutterChoices)
        if (std::abs(c - degrees) < std::abs(best - degrees)) best = c;
    return best;
}

std::string clock_text(double seconds) {
    const long s = long(std::max(0.0, seconds) + 0.5);
    char b[32];
    if (s >= 3600) std::snprintf(b, sizeof b, "%ld:%02ld:%02ld", s / 3600, s / 60 % 60, s % 60);
    else std::snprintf(b, sizeof b, "%ld:%02ld", s / 60, s % 60);
    return b;
}

int ticks_per_frame(double tick_hz, int fps) { return std::max(1, int(std::lround(tick_hz / std::max(fps, 1)))); }

u32 frame_count(u64 ticks, int ticks_per_frame) {
    const u64 k = u64(std::max(ticks_per_frame, 1));
    return u32((ticks + k - 1) / k);
}

} // namespace video_export

using namespace video_export;

// ---- The settings ----

int VideoExportSettings::width() const {
    const int w = int(std::lround(double(height) * (wide ? 16.0 / 9.0 : 4.0 / 3.0)));
    return (w + 1) & ~1;
}

VideoExportSettings VideoExportSettings::load(const IniDocument& c, const VideoExportSettings& d, std::span<const std::string> cameras) {
    auto num = [&](const char* key, int def) {
        const auto v = c.get("video_export", key);
        return v ? std::atoi(v->c_str()) : def;
    };
    auto on = [&](const char* key, bool def) {
        const auto v = c.get("video_export", key);
        return v ? *v != "off" : def;
    };
    VideoExportSettings s = d;
    if (const auto v = c.get("video_export", "output")) s.mp4 = *v != "png";
    s.fps = num("fps", d.fps) == 60 ? 60 : num("fps", d.fps) == 30 ? 30 : d.fps;
    s.height = saved_height(num("height", d.height), d.height);
    if (const auto v = c.get("video_export", "aspect")) s.wide = *v != "4:3";
    s.shutter = c.get("video_export", "shutter") ? saved_shutter(num("shutter", d.shutter)) : d.shutter;
    s.samples = num("samples", d.samples);
    if (index_of(kSampleChoices, s.samples) < 0) s.samples = d.samples;
    s.reflections = num("reflections", d.reflections);
    if (index_of(kReflectionChoices, s.reflections) < 0) s.reflections = d.reflections;
    s.sound = on("sound", d.sound);
    s.music = on("music", d.music);
    s.camera = 0;
    if (const auto v = c.get("video_export", "replay_camera"))
        for (size_t i = 0; i < cameras.size(); ++i)
            if (to_lower(cameras[i]) == to_lower(*v)) s.camera = int(i);
    return s;
}

void VideoExportSettings::save(IniDocument& c, std::span<const std::string> cameras) const {
    c.set("video_export", "output", mp4 ? "mp4" : "png");
    c.set("video_export", "fps", std::to_string(fps));
    c.set("video_export", "height", std::to_string(height));
    c.set("video_export", "aspect", wide ? "16:9" : "4:3");
    c.set("video_export", "shutter", std::to_string(shutter));
    c.set("video_export", "samples", std::to_string(samples));
    c.set("video_export", "reflections", std::to_string(reflections));
    c.set("video_export", "sound", sound ? "on" : "off");
    c.set("video_export", "music", music ? "on" : "off");
    if (camera >= 0 && size_t(camera) < cameras.size()) c.set("video_export", "replay_camera", to_lower(cameras[size_t(camera)]));
}

// ---- The setup panel ----

namespace {
const char* size_name(int height) {
    switch (height) {
    case 480: return "480p";
    case 720: return "720p";
    case 1080: return "1080p";
    default: return "4K";
    }
}
} // namespace

void VideoExportSetup::open(const VideoExportSettings& s) {
    settings_ = s;
    row_ = kRecord;
    song_hold_ = {}; // (L1 / R1 repeat only after a press here)
    record_ = back_ = song_ = {};
    scroll_ = {};
    fields_ = {};
    reveal_ = true;
}

void VideoExportSetup::step(VideoExportHost& host, int row, int dir) {
    VideoExportSettings& s = settings_;
    auto step_in = [&](const auto& list, int v) {
        const int i = std::clamp(std::max(0, index_of(list, v)) + dir, 0, int(std::size(list)) - 1);
        return list[i];
    };
    const VideoExportSettings before = s;
    switch (row) {
    case kCamera: {
        const int n = int(host.cameras().size());
        if (n < 2 || !host.camera_choosable()) return host.menu_sound(VideoExportHost::Sound::Disabled);
        s.camera = (s.camera + (dir < 0 ? n - 1 : 1)) % n;
        break;
    }
    case kOutput:
        if (!Mp4Writer::available()) {
            host.menu_sound(VideoExportHost::Sound::Disabled);
            host.notice("MP4 is only on Windows, Android and Mac for now: PNG frames");
            return;
        }
        s.mp4 = !s.mp4;
        break;
    case kFps: s.fps = s.fps == 30 ? 60 : 30; break;
    case kSize: s.height = step_in(kHeights, s.height); break;
    case kAspect: s.wide = !s.wide; break;
    case kShutter: s.shutter = step_in(kShutterChoices, s.shutter); break;
    case kSamples: s.samples = step_in(kSampleChoices, s.samples); break;
    case kReflections: s.reflections = step_in(kReflectionChoices, s.reflections); break;
    case kSound: s.sound = !s.sound; break;
    case kMusic:
        if (!s.sound) return host.menu_sound(VideoExportHost::Sound::Disabled);
        s.music = !s.music;
        break;
    default: return;
    }
    const bool same = before.mp4 == s.mp4 && before.fps == s.fps && before.height == s.height && before.wide == s.wide &&
                      before.shutter == s.shutter && before.samples == s.samples && before.reflections == s.reflections &&
                      before.sound == s.sound && before.music == s.music && before.camera == s.camera;
    if (same) return host.menu_sound(VideoExportHost::Sound::Disabled); // (at the list's end)
    host.menu_sound(VideoExportHost::Sound::Cursor);
    host.settings_changed(s);
}

VideoExportSetup::Result VideoExportSetup::update(VideoExportHost& host, const MenuInput& m, std::span<const PointerInput::Action> pointer,
                                                  double dt) {
    using K = PointerInput::Action::Kind;
    const bool songs = settings_.sound && settings_.music;
    auto back = [&] {
        host.menu_sound(VideoExportHost::Sound::Cancel);
        return Result::Back;
    };
    if (row_ < first_row(host)) row_ = first_row(host);
    scroll_.tick(dt);
    for (const auto& a : pointer) {
        if (a.kind == K::Back) return back();
        const auto hit = fields_.input(a, scroll_);
        if (a.kind != K::Click && a.kind != K::Hover) continue;
        if (songs && song_.contains(a.x, a.y)) {
            if (a.kind == K::Click) host.skip_song(a.x < song_.x + song_.w / 2 ? -1 : 1);
            continue;
        }
        if (record_.contains(a.x, a.y)) row_ = kRecord;
        else if (back_.contains(a.x, a.y)) row_ = kBack;
        else if (hit.row >= first_row(host)) row_ = hit.row;
        else continue;
        if (a.kind == K::Hover) continue;
        if (row_ == kRecord) return Result::Record;
        if (row_ == kBack) return back();
        step(host, row_, hit.kind == MenuFields::Kind::Less ? -1 : 1);
    }
    // The song panel's L1 / R1 (held: they keep skipping).
    if (songs) {
        const int pressed = m.pressed(PadButton::R1) ? 1 : m.pressed(PadButton::L1) ? -1 : 0;
        const int held = pressed ? pressed : m.held(PadButton::R1) ? 1 : m.held(PadButton::L1) ? -1 : 0;
        if (int dir = song_hold_.update(pressed, held, dt)) host.skip_song(dir);
    }
    if (m.pressed(PadButton::Circle) || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Select)) return back();
    if (const int v = m.vertical()) {
        const int first = first_row(host), n = kRows - first;
        row_ = first + (row_ - first + (v > 0 ? 1 : n - 1)) % n;
        reveal_ = true;
        scroll_.stop();
        host.menu_sound(VideoExportHost::Sound::Cursor);
    }
    if (const int h = m.horizontal()) {
        reveal_ = true;
        step(host, row_, h > 0 ? 1 : -1);
    }
    if (m.pressed(PadButton::Cross) || m.pressed(PadButton::Start)) {
        if (row_ == kBack) return back();
        if (row_ == kRecord) return Result::Record;
        reveal_ = true;
        step(host, row_, 1);
    }
    return Result::None;
}

void VideoExportSetup::render(VideoExportHost& host, Ui& ui, std::optional<u64> ticks, double tick_hz) {
    const VideoExportSettings& s = settings_;
    const int first = first_row(host), rows = kRecord - first;
    const auto& p = ui.palette();
    const UiRect safe = ui.safe();
    const float pitch = ui.touch() ? 44 : 25, header = 36, actions = ui.touch() ? 50 : 40;
    const float song_h = s.sound && s.music ? (ui.touch() ? 46 : 37) : 0;
    const float w = std::min(safe.w - 12, 462.0f);
    const float h = std::min(safe.h - song_h - 10, header + float(rows) * pitch + actions);
    const float x = safe.x + (safe.w - w) / 2, y = safe.y + (safe.h - h - song_h) / 2;
    ui.fill(0, 0, ui.width(), ui.height(), Color{0,0,0,125});
    ui.fill(x, y, w, h, p.dark);
    ui.gradient({x, y, w, header}, p.chrome, p.panel);
    ui.label({x + 12, y, 138, header}, "Video export", 20, p.ink, 0, FontFace::Title);
    char info[80];
    if (ticks && tick_hz > 0) {
        const int k = ticks_per_frame(tick_hz, s.fps);
        const u32 frames = frame_count(*ticks, k);
        std::snprintf(info, sizeof info, "%u frames   %s", frames, clock_text(double(frames) * k / tick_hz).c_str());
    } else {
        std::snprintf(info, sizeof info, "Full replay   %d fps", s.fps);
    }
    ui.label({x + 150, y, w - 162, header}, info, 15, p.muted, 1);
    char size[48], fps[16], shutter[24], samples[24], reflections[24];
    std::snprintf(size, sizeof size, "%s  (%d x %d)", size_name(s.height), s.width(), s.height);
    std::snprintf(fps, sizeof fps, "%d fps", s.fps);
    if (s.shutter == 0) std::snprintf(shutter, sizeof shutter, "0 (no blur)");
    else std::snprintf(shutter, sizeof shutter, "%d deg", s.shutter);
    std::snprintf(samples, sizeof samples, "%d a frame", s.samples);
    std::snprintf(reflections, sizeof reflections, "%d a frame", s.reflections);
    const std::span<const std::string> cameras = host.cameras();
    const bool camera_ok = cameras.size() > 1 && host.camera_choosable();
    const std::string camera = cameras.empty() ? std::string() : cameras[camera_ok ? size_t(std::clamp(s.camera, 0, int(cameras.size()) - 1)) : 0];
    const std::string values[] = {camera,   s.use_mp4() ? "MP4" : "PNG frames", fps,     size, s.wide ? "16:9" : "4:3", shutter,
                                  samples,  reflections,                        s.sound ? "On" : "Off", !s.sound ? "-" : s.music ? "On" : "Off"};
    static constexpr const char* kNames[] = {"Replay camera", "Output",      "Frame rate", "Size",  "Aspect",
                                             "Shutter angle", "Samples",     "Reflections", "Sound", "Music"};
    const UiRect view{x, y + header, w, h - header - actions};
    scroll_.layout(view, float(rows) * pitch, pitch);
    if (reveal_ && row_ < kRecord) scroll_.show_row(row_ - first);
    reveal_ = false;
    fields_.places.clear();
    {
        MenuClip clip(ui, view);
        ui.fill(view.x, view.y, view.w, view.h, p.paper);
        for (int j = scroll_.first(); j < std::min(rows, scroll_.end()); ++j) {
            const int i = j + first;
            const bool dim = (i == kMusic && !s.sound) || (i == kCamera && !camera_ok) || (i == kOutput && !Mp4Writer::available());
            MenuField field{MenuField::Style::Choice, kNames[i], values[i]};
            field.steps = true;
            field.enabled = !dim;
            fields_.places.push_back(field.draw(ui, scroll_.row(j), i == row_, fields_.pressed() == i, i));
        }
        scroll_.draw(ui, true);
    }
    back_ = {x + 6, view.bottom() + 2, (w - 16) / 2, actions - 4};
    record_ = {back_.right() + 4, back_.y, back_.w, back_.h};
    menu_button(ui, back_, ui.touch() ? "Back" : "{Circle} Back", row_ == kBack);
    menu_button(ui, record_, ui.touch() || row_ != kRecord ? "Record" : "{Cross} Record", row_ == kRecord);
    song_ = song_h > 0 ? host.draw_song(ui, y + h + 5) : UiRect{};
    if (song_.w > 0 && ui.touch()) {
        song_.y = y + h + 1;
        song_.h = song_h - 1;
    }
}

// ---- The plan ----

void VideoExportPlan::start(const VideoExportSettings& s, double tick_hz, u64 ticks) {
    *this = {};
    s_ = s;
    s_.samples = std::max(s_.samples, 1);
    tick_hz_ = tick_hz > 0 ? tick_hz : 60;
    k_ = video_export::ticks_per_frame(tick_hz_, s_.fps);
    total_ = frame_count(ticks, k_);
    shutter_ticks_ = float(s_.shutter) / 360.0f * float(k_);
}

void VideoExportPlan::stepped(bool at_end) {
    at_end_ = at_end_ || at_end;
    plan_tick();
}

namespace {
// The frame's tick (0 .. k - 1) a render at `tau` ticks from the frame's start is drawn in: the one ending at or after it (at
// the frame's start: its first, at the tick's start).
int frame_tick_of(float tau) { return tau <= 0 ? 0 : int(std::ceil(tau)) - 1; }
} // namespace

// This tick's renders: from the frame's next, those whose time (ticks from the frame's start) falls in it, at that time from
// this tick's end; at the replay's end every one left, the later ones at the end.
void VideoExportPlan::plan_tick() {
    const int n = s_.samples;
    frame_end_ = sub_ + 1 >= k_ || at_end_;
    const race::PhotoShutter shutter{0.0f, shutter_ticks_};
    tick_first_ = next_;
    tick_t_.clear();
    for (int j = next_; j < n; ++j) {
        const float tau = race::photo_sample(race::photo_sample_in_time(j, n), n, shutter).t;
        // (One at a tick's end exactly is drawn there, that tick's own picture; one at the frame's start, in its first tick.)
        const int in = frame_tick_of(tau);
        if (in > sub_ && !at_end_) break;
        tick_t_.push_back(in > sub_ ? 0.0f : std::clamp(tau - float(sub_ + 1), -1.0f, 0.0f));
    }
    tick_end_ = tick_first_ + int(tick_t_.size());
    step_done_ = tick_t_.empty() && !frame_end_;
    if (step_done_) ++sub_;
}

void VideoExportPlan::begin_frame(int batch) {
    batch_ = std::max(batch, 1);
    drawn_ = 0;
    preview_drawn_ = false;
}

std::optional<VideoExportPlan::Render> VideoExportPlan::next() {
    using A = render::DrawOptions::Accumulate;
    if (failed_ || finished_) return std::nullopt;
    Render r;
    if (step_done_ || next_ >= tick_end_) {
        if (preview_drawn_ || drawn_ > 0) return std::nullopt;
        preview_drawn_ = true;
        r.mode = any_ ? A::Show : A::Off;
        r.ends_frame = !step_done_ && frame_end_ && any_;
        if (!step_done_ && frame_end_ && !any_) failed_ = true; // (no render at all: nothing to write)
        return r;
    }
    if (drawn_ >= batch_) return std::nullopt;
    const int n = s_.samples, j = next_;
    r.mode = A::Add;
    r.index = j;
    r.sample = race::photo_sample(race::photo_sample_in_time(j, n), n, race::PhotoShutter{0.0f, shutter_ticks_});
    r.sample.t = tick_t_[size_t(j - tick_first_)];
    r.reset_first = fresh_;
    r.first_in_tick = j == tick_first_;
    const bool last_here = j + 1 >= tick_end_ || drawn_ + 1 >= batch_;
    r.quiet = !last_here;
    r.ends_frame = j + 1 >= tick_end_ && frame_end_;
    r.wait_gpu = queued_ + 1 >= kQueued; // (counted across app frames: the GPU may still hold the last one's)
    // The reflection map: at the first render of each of the frame's groups, for the middle of the group's stretch of the
    // shutter (from this tick's end, -1 .. 0).
    const int per = std::max(1, n / std::clamp(s_.reflections, 1, n));
    r.env = j % per == 0 || !env_ok_;
    if (r.env) {
        const int groups = (n + per - 1) / per;
        const float mid = shutter_ticks_ * (float(j / per) + 0.5f) / float(groups);
        r.env_t = std::clamp(mid - float(sub_ + 1), -1.0f, 0.0f);
    }
    return r;
}

void VideoExportPlan::rendered(const Render& r, bool env_ok) {
    if (r.mode != render::DrawOptions::Accumulate::Add) return;
    if (r.reset_first) fresh_ = false;
    if (r.env) env_ok_ = env_ok;
    any_ = true;
    queued_ = r.wait_gpu ? 0 : queued_ + 1;
    ++drawn_, ++next_;
    if (next_ >= tick_end_ && !frame_end_) step_done_ = true, ++sub_; // (the tick's renders drawn: the next tick)
}

void VideoExportPlan::frame_written() {
    ++done_;
    // The next frame: the mean emptied as its first render is added (until then the preview keeps this one).
    fresh_ = true;
    sub_ = 0, next_ = 0, tick_first_ = tick_end_ = 0;
    tick_t_.clear();
    step_done_ = true;
    if (at_end_) finished_ = true;
}

// ---- The recording ----

bool VideoExport::start(const Start& st) {
    plan_.start(st.settings, st.tick_hz, st.ticks);
    const VideoExportSettings& s = plan_.settings();
    title_ = st.title;
    // <folder>videos/<prefix>-video-<date>-<time>, a number after it when that is taken.
    const std::string videos = st.folder + "videos";
    host_make_dir(videos); // (there already: fine)
    SDL_Time now = 0;
    SDL_DateTime t{};
    char name[64];
    std::snprintf(name, sizeof name, "%s-video", st.prefix.c_str());
    if (SDL_GetCurrentTime(&now) && SDL_TimeToDateTime(now, &t, true))
        std::snprintf(name, sizeof name, "%s-video-%04d%02d%02d-%02d%02d%02d", st.prefix.c_str(), t.year, t.month, t.day, t.hour,
                      t.minute, t.second);
    path_ = videos + "/" + name;
    for (int n = 2; host_path_exists(path_ + ".mp4") || host_path_exists(path_); ++n) path_ = videos + "/" + name + "-" + std::to_string(n);
    const double fps = plan_.fps();
    if (s.use_mp4()) {
        const u32 w = u32(s.width()), h = u32(s.height);
        use_mp4_ = mp4_.start(path_ + ".mp4", w, h, fps, mp4_bitrate(w, h, fps), s.sound);
        if (!use_mp4_) {
            LOG_WARN("Video export: no MP4 (%s); PNG frames instead", mp4_.error_text().c_str());
            error_ = "No MP4 encoder: recording PNG frames";
        }
    }
    if (!use_mp4_ && !png_.start(path_)) {
        error_ = "Could not make the video folder";
        return false;
    }
    if (!use_mp4_ && s.sound && !wav_.open(path_ + "/audio.wav", Mp4Writer::kAudioRate, 2)) LOG_WARN("Video export: no audio.wav");
    start_ns_ = SDL_GetTicksNS();
    LOG_INFO("Video export: %u frames at %.3f fps, %d x %d, %d degree shutter, %d samples, %d reflections, sound %s, music %s, into %s",
             plan_.total(), fps, s.width(), s.height, s.shutter, s.samples, s.reflections, s.sound ? "on" : "off",
             s.music ? "on" : "off", output_path().c_str());
    return true;
}

void VideoExport::stepped(AudioEngine& audio, bool at_end) {
    const VideoExportSettings& s = plan_.settings();
    const double rate = Mp4Writer::kAudioRate, hz = plan_.tick_hz();
    const u64 a0 = u64(std::llround(double(ticks_) * rate / hz)), a1 = u64(std::llround(double(ticks_ + 1) * rate / hz));
    ++ticks_;
    std::vector<s16> pcm(size_t(a1 - a0) * 2);
    audio.capture(pcm.data(), size_t(a1 - a0), s.music); // (always: the music's clock)
    if (s.sound && !plan_.failed()) {
        if (use_mp4_) mp4_.push_audio(std::move(pcm));
        else if (wav_.is_open()) wav_.write(pcm.data(), pcm.size());
    }
    plan_.stepped(at_end);
}

int VideoExport::begin_frame() {
    const u64 now = SDL_GetTicksNS();
    if (last_frame_ns_) {
        const double ms = double(now - last_frame_ns_) / 1e6; // (the last app frame, its present included)
        if (ms < kFrameMs) batch_ = std::min(batch_ * 2, plan_.settings().samples);
        else if (ms > 2 * kFrameMs) batch_ = std::max(batch_ / 2, 1);
    }
    last_frame_ns_ = now;
    plan_.begin_frame(batch_);
    return batch_;
}

bool VideoExport::push_frame(std::vector<u32> rgba, int width, int height) {
    const u64 t0 = SDL_GetTicksNS();
    const bool pushed = !plan_.failed() && (use_mp4_ ? mp4_.push(u32(width), u32(height), std::move(rgba))
                                                     : png_.push(u32(width), u32(height), std::move(rgba)));
    push_ns_ += SDL_GetTicksNS() - t0;
    if (!pushed) {
        plan_.fail();
        return false;
    }
    plan_.frame_written();
    return true;
}

bool VideoExport::stop_asked(const MenuInput& m, std::span<const PointerInput::Action> pointer) const {
    if (m.pressed(PadButton::Circle) || m.pressed(PadButton::Start)) return true;
    for (const PointerInput::Action& a : pointer)
        if (a.kind == PointerInput::Action::Kind::Click && stop_.contains(a.x, a.y)) return true;
    return false;
}

std::string VideoExport::finish(bool stopped) {
    const VideoExportSettings& s_ = plan_.settings();
    const double fps_ = plan_.fps();
    const int k_ = plan_.ticks_per_frame();
    bool failed = plan_.failed();
    u32 n = 0;
    if (use_mp4_) { // (closed properly, a stopped one too: a playable video of its frames)
        mp4_.finish();
        n = mp4_.frames_written();
        if (mp4_.error()) failed = true, LOG_WARN("Video export: %s", mp4_.error_text().c_str());
    } else {
        png_.finish();
        wav_.close();
        n = png_.frames_written();
        failed = failed || png_.error();
        // How to make a video of it (ffmpeg reads the segments one after another, as they are).
        std::string files;
        for (u32 i = 0; i < png_.files(); ++i) files += (i ? "|" : "") + PngStreamWriter::segment_name(i);
        std::string text = title_ + " video export\n";
        char line[512];
        std::snprintf(line, sizeof line,
                      "%u frames at %.3f fps (%d replay tick%s each), %d x %d, %d renders each, %d degree shutter.\n"
                      "frames-NNN.pngs: PNG pictures one after another, %u in each file.\n\nA video with ffmpeg:\n",
                      n, fps_, k_, k_ == 1 ? "" : "s", s_.width(), s_.height, s_.samples, s_.shutter, 600u);
        text += line;
        std::snprintf(line, sizeof line, "ffmpeg -framerate %.3f -f image2pipe -c:v png -i \"concat:", fps_);
        text += line + files + "\"";
        text += s_.sound ? " -i audio.wav" : "";
        text += " -c:v libx264 -pix_fmt yuv420p -crf 16";
        text += s_.sound ? " -c:a aac -b:a 192k -shortest" : "";
        text += " video.mp4\n";
        write_host_file(path_ + "/README.txt", ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
    }
    const double secs = double(SDL_GetTicksNS() - start_ns_) / 1e9;
    LOG_INFO("Video export: %s, %u frames (%.1f s of video) in %.1f s, %s", failed ? "failed" : stopped ? "stopped" : "done", n,
             double(n) / fps_, secs, output_path().c_str());
    if (n)
        LOG_INFO("Video export: a frame took %.1f ms on average, %.1f of it waiting for the writer", secs * 1e3 / n,
                 double(push_ns_) / 1e6 / n);
    char msg[96];
    std::snprintf(msg, sizeof msg, "%s: %u frames saved%s",
                  failed ? "Video export failed" : stopped ? "Video export stopped" : "Video exported", n, use_mp4_ ? " (MP4)" : "");
    return msg;
}

std::string VideoExport::discard() {
    if (use_mp4_) {
        mp4_.finish();
        host_remove(path_ + ".mp4");
    } else {
        png_.finish();
        wav_.close();
        for (const HostDirEntry& f : host_dir_entries(path_)) host_remove(path_ + "/" + f.name);
        host_remove(path_);
    }
    plan_.fail();
    LOG_INFO("Video export: the replay could not be played again; %s removed", output_path().c_str());
    return "Video export failed: the replay could not be played";
}

namespace {
constexpr float kPanelH = 74, kPanelBottom = 16;
}

SDL_FRect VideoExport::preview_rect(const SDL_FRect& screen) const {
    const VideoExportSettings& s_ = plan_.settings();
    const float want = float(s_.width()) / float(s_.height);
    SDL_FRect room = screen;
    room.h = std::max(screen.h * 0.5f, screen.h - kPanelH - kPanelBottom - 8);
    SDL_FRect f = room;
    if (room.w > room.h * want) f.w = room.h * want, f.x = room.x + (room.w - f.w) / 2;
    else f.h = room.w / want, f.y = room.y + (room.h - f.h) / 2;
    return f;
}

void VideoExport::render_panel(Ui& ui, bool touch) const {
    const VideoExportSettings& s_ = plan_.settings();
    const double fps_ = plan_.fps();
    const u32 total_ = plan_.total(), done_ = plan_.frames();
    const auto& p = ui.palette();
    const UiRect safe = ui.safe();
    const float w = std::min(482.0f, safe.w - 12), x = safe.x + (safe.w - w) / 2;
    const float y = std::min(safe.bottom() - kPanelH - 2, ui.height() - kPanelH - kPanelBottom);
    ui.fill(x, y, w, kPanelH, p.dark);
    stop_ = {x + w - 100, y + 7, 94, 46};
    menu_button(ui, stop_, touch || ui.touch() ? "Stop" : "{Circle} Stop");
    const float text_w = w - 115;
    char what[80];
    std::snprintf(what, sizeof what, "%s   %dx%d   %.0f fps   %d deg   x%d", use_mp4_ ? "MP4" : "PNG", s_.width(), s_.height, fps_,
                  s_.shutter, s_.samples);
    ui.label({x + 10, y + 2, text_w, 19}, what, 15, p.muted);
    const float frac = total_ ? std::min(1.0f, float(done_) / float(total_)) : 0.0f;
    char line[96];
    std::snprintf(line, sizeof line, "Frame %u / %u   %.1f%%", done_, total_, double(frac) * 100);
    ui.label({x + 10, y + 19, text_w, 20}, line, 17, p.ink);
    const double elapsed = double(SDL_GetTicksNS() - start_ns_) / 1e9;
    const std::string left = done_ >= 5 ? clock_text(elapsed / done_ * double(total_ - std::min(total_, done_))) + " left" : "Estimating time left";
    ui.label({x + 10, y + 39, text_w, 18}, clock_text(elapsed) + " elapsed   " + left, 15, p.muted);
    ui.fill(x + 10, y + kPanelH - 14, w - 20, 6, p.chrome);
    ui.fill(x + 10, y + kPanelH - 14, (w - 20) * frac, 6, p.edge);
    ui.fill(x + 10, y + kPanelH - 6, (w - 20) * float(std::min(plan_.frame_renders(), s_.samples)) / float(std::max(s_.samples, 1)), 2, p.ink);
}

} // namespace gt3r
