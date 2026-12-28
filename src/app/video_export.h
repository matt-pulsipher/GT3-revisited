#pragma once

// A replay's video export (ours), as each game's race screen runs it: the setup panel over the held replay, then the replay
// played again from its start, each frame of the video built from `samples` renders across the shutter and written to an
// MP4 (formats/mp4_writer.h: Windows, Android, macOS) or as PNG frames with a WAV (formats/png_stream.h), the sound captured
// on the export's clock a tick at a time. Game independent: the game draws each render, steps its replay a tick when asked,
// and gives the song panel, the replay camera's choices and its menu sounds (VideoExportHost).
//
// The setup panel: Replay camera (when the game has choices), Output (MP4 / PNG frames), Frame rate (30 / 60), Size (480p to
// 4K), Aspect (16:9 / 4:3), Shutter angle (0 to 360 degrees), Samples (8 to 64 renders a frame), Reflections (the car's
// reflection map 4, 8 or 16 times a frame), Sound, Music, RECORD and Back, kept in [video_export]; under it, with the music
// on, the game's song panel (L1 / R1, or a tap on its halves): the song the video starts with. Up / Down a row, Left / Right
// its value (Cross: the next), Circle (Triangle, Select) back; tap a row to advance, or its minus and plus to step either way.
//
// The recording (VideoExport): a frame of the video is ticks_per_frame replay ticks (a 60th of a second each: one at 60 fps,
// two at 30). Its renders each fall at their own time while the shutter is open (the angle's share of the frame, opening at
// the frame's start, the moment its time in the video stands for, so the picture keeps with the sound at every angle), in
// time order, each nudged by its own fraction of a pixel and, where the replay draws its depth of field, through its own
// point of the lens. The replay steps a tick at a time; after each, the renders whose time falls in that tick are drawn there
// (the game's cars and camera between the tick before and this one, `t` from -1 to 0), as many an app frame as keep the app
// frame near kFrameMs, at most kQueued of them waiting on the GPU at once. A render exactly at a tick's end is drawn in that
// tick, unless it is the frame's start, drawn at the start of the frame's first tick. The renders go into the view's running
// mean; the last frame's mean stays on screen until the next frame's first render is added (a shutter under 360 degrees
// leaves a frame's last ticks without renders). At the frame's last tick the mean is read back and written. The replay's end
// ends the frame it falls in (the renders past it at its last instant) and the export. The car's reflection map is built
// `reflections` times a frame, each for a group of renders in a row.

#include "app/landscape.h"
#include "formats/mp4_writer.h"
#include "formats/png_stream.h"
#include "formats/wav_writer.h"
#include "race/photo_camera.h"
#include "race/race_audio.h"
#include "render/view3d.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace gt3r {

class AudioEngine;
class IniDocument;

namespace video_export {

inline constexpr int kHeights[] = {480, 720, 1080, 2160};
inline constexpr int kShutterChoices[] = {0, 45, 90, 180, 270, 360}; // degrees
inline constexpr int kSampleChoices[] = {8, 16, 32, 64};
inline constexpr int kReflectionChoices[] = {4, 8, 16};

// A saved height: 360p (offered before 480p) reads as 480p, any other not offered as `fallback`.
int saved_height(int height, int fallback = 1080);
// A saved angle not offered (135, offered before 270 and 360): the nearest that is, the smaller on a tie.
int saved_shutter(int degrees);
// "0:42", "1:02:03".
std::string clock_text(double seconds);
// The replay ticks a frame of the video: the ticks a second over the frames a second, at least 1.
int ticks_per_frame(double tick_hz, int fps);
// The frames of a replay of `ticks` ticks: one at the end of every ticks_per_frame ticks, the last at the replay's end.
u32 frame_count(u64 ticks, int ticks_per_frame);

} // namespace video_export

// The setup panel's choices ([video_export]).
struct VideoExportSettings {
    bool mp4 = true;     // an MP4 where Mp4Writer::available(), else PNG frames
    int fps = 30;        // 30 or 60
    int height = 1080;   // video_export::kHeights
    bool wide = true;    // 16:9 (else 4:3)
    int shutter = 180;   // degrees: video_export::kShutterChoices
    int samples = 16;    // renders a frame: video_export::kSampleChoices
    int reflections = 4; // the car's reflection map this many times a frame: video_export::kReflectionChoices
    bool sound = true;   // a sound track (the MP4's AAC, or audio.wav beside PNG frames)
    bool music = true;   // the race music in it (else the effects alone)
    int camera = 0;      // the replay camera: the game's choices (VideoExportHost::cameras), 0 the first
    bool use_mp4() const { return mp4 && Mp4Writer::available(); }
    int width() const; // the height at the aspect, even
    bool operator==(const VideoExportSettings&) const = default;

    // [video_export] in `c`: each value missing or not offered `defaults`'s (a height and an angle offered before: the
    // nearest, saved_height and saved_shutter). `cameras`: the game's replay cameras (replay_camera, lower case).
    static VideoExportSettings load(const IniDocument& c, const VideoExportSettings& defaults, std::span<const std::string> cameras = {});
    void save(IniDocument& c, std::span<const std::string> cameras = {}) const;
};

// What a game gives the setup panel and the recording.
class VideoExportHost {
public:
    virtual ~VideoExportHost() = default;
    // The replay camera row's values (none: no row), and whether it can be changed now (else dimmed at the first).
    virtual std::span<const std::string> cameras() const { return {}; }
    virtual bool camera_choosable() const { return true; }
    // The song panel under the setup (shown with the sound and the music on): drawn from `y` down, and where (its taps).
    virtual UiRect draw_song(Ui& ui, float y) { return {}; }
    virtual void skip_song(int dir) {} // L1 / R1, or a tap on its halves: -1 the previous song, 1 the next
    enum class Sound { Cursor, Ok, Cancel, Disabled };
    virtual void menu_sound(Sound s) {}
    virtual void notice(const std::string& text) = 0; // a message on the screen
    virtual void settings_changed(const VideoExportSettings& s) = 0; // to keep (VideoExportSettings::save)
};

// The setup panel over the held replay.
class VideoExportSetup {
public:
    enum class Result { None, Record, Back };
    // The panel opened: its cursor on RECORD.
    void open(const VideoExportSettings& s);
    VideoExportSettings& settings() { return settings_; }
    const VideoExportSettings& settings() const { return settings_; }
    // One frame's input: the pad's (`m`) and the pointer's actions.
    Result update(VideoExportHost& host, const MenuInput& m, std::span<const PointerInput::Action> pointer, double dt);
    // The panel, in the middle of `ui`, and the game's song panel under it. `ticks`: the replay's length at `tick_hz` (none:
    // not known before it is played).
    void render(VideoExportHost& host, Ui& ui, std::optional<u64> ticks, double tick_hz);
    int row() const { return row_; }

    enum Row : int { kCamera, kOutput, kFps, kSize, kAspect, kShutter, kSamples, kReflections, kSound, kMusic, kRecord, kBack, kRows };

private:
    void step(VideoExportHost& host, int row, int dir);
    bool shown(const VideoExportHost& host, int row) const { return row != kCamera || !host.cameras().empty(); }
    int first_row(const VideoExportHost& host) const { return shown(host, kCamera) ? kCamera : kOutput; }
    VideoExportSettings settings_;
    int row_ = kRecord;
    race::SongSkipHold song_hold_;
    UiRect song_{}, record_{}, back_{};
    MenuScroll scroll_;
    MenuFields fields_;
    bool reveal_ = true;
};

// A recording's renders across the replay's ticks (VideoExport's; no output).
class VideoExportPlan {
public:
    static constexpr int kQueued = 4; // renders waiting on the GPU at most (Render::wait_gpu)
    void start(const VideoExportSettings& s, double tick_hz, u64 ticks);
    const VideoExportSettings& settings() const { return s_; }
    int ticks_per_frame() const { return k_; }
    double tick_hz() const { return tick_hz_; }
    double fps() const { return tick_hz_ / k_; }
    u32 total() const { return total_; }
    u32 frames() const { return done_; }
    int frame_renders() const { return next_; } // the frame's renders drawn
    bool failed() const { return failed_; }
    void fail() { failed_ = true; }
    bool finished() const { return finished_; } // the replay's end written

    // The replay steps a tick now (the last tick's renders are drawn).
    bool want_step() const { return !finished_ && !failed_ && step_done_; }
    // After a tick: its renders planned. `at_end`: the replay's last tick.
    void stepped(bool at_end);
    // An app frame's drawing begins: at most `batch` renders in it.
    void begin_frame(int batch);
    struct Render {
        render::DrawOptions::Accumulate mode = render::DrawOptions::Accumulate::Off; // Add: a render; Show / Off: the preview
        race::PhotoSample sample; // its time (t: ticks from the end of the tick last stepped, -1 .. 0), pixel nudge and lens point
        int index = 0;            // its place among the frame's renders, in time order
        bool reset_first = false; // the running mean emptied before it (the frame's first)
        bool first_in_tick = false; // the tick's first (the course's animations step once a tick)
        bool quiet = false;       // not this app frame's last: the mean need not go to the screen after it
        bool env = false;         // the car's reflection map built for it (else the last one kept)
        float env_t = 0;          // when it is built: the middle of its group of renders (ticks, as `t`, at most 0)
        bool wait_gpu = false;    // after it, wait for the GPU (each render takes fresh copies of the view's targets while
                                  // the last ones are queued: kQueued at most, across app frames, so the next reuse the
                                  // finished ones)
        bool ends_frame = false;  // after it, the mean is the frame: read it back and write it (frame_written)
    };
    // This app frame's next render (none: its renders drawn). Once an app frame with nothing to add: the preview, the mean
    // so far (Show; Off before any render), which at a frame's end with its renders drawn is the frame.
    std::optional<Render> next();
    // After drawing a render: `env_ok` whether its reflection map is there (a failed one is built again at the next).
    void rendered(const Render& r, bool env_ok = true);
    // The frame read back and written: the next frame's.
    void frame_written();

private:
    void plan_tick();
    VideoExportSettings s_;
    double tick_hz_ = 60;
    int k_ = 2;
    float shutter_ticks_ = 1;
    u32 total_ = 0, done_ = 0;
    int sub_ = 0;       // the frame's tick being drawn (0 .. k - 1)
    int next_ = 0;      // the frame's next render, in time order
    int tick_first_ = 0, tick_end_ = 0; // this tick's renders
    std::vector<float> tick_t_;          // their times (ticks from this tick's end)
    bool step_done_ = true;  // this tick's renders drawn (or none): the replay may step
    bool frame_end_ = false; // this tick ends a frame
    bool at_end_ = false, finished_ = false, failed_ = false;
    bool fresh_ = true;      // a frame's picture read (or none yet): the mean emptied as the next frame's first render is added
    bool any_ = false;       // the mean holds a render
    bool env_ok_ = false;
    bool preview_drawn_ = false; // the preview shown this app frame
    int batch_ = 1, drawn_ = 0;  // renders this app frame may draw, and has
    int queued_ = 0;             // renders drawn since the last wait for the GPU (across app frames)
};

// One recording: the plan (VideoExportPlan), the output and the sound.
class VideoExport {
public:
    using Render = VideoExportPlan::Render;
    static constexpr int kQueued = VideoExportPlan::kQueued;
    struct Start {
        std::string folder;          // the videos' folder goes in it (made if missing; ends in a separator or is empty)
        std::string prefix = "gt3r"; // the file's name: <prefix>-video-<date>-<time>.mp4 (or the PNG frames' folder)
        std::string title = "GT3 Revisited"; // the PNG frames' README
        VideoExportSettings settings;
        double tick_hz = 60;  // the replay's ticks a second
        u64 ticks = 0;        // the replay's length (its frames' count)
    };
    // The output started: an MP4 (where it can; else PNG frames, error() saying so). False: none (error() says why).
    bool start(const Start& s);
    const std::string& error() const { return error_; }
    const VideoExportSettings& settings() const { return plan_.settings(); }
    const VideoExportPlan& plan() const { return plan_; }
    bool failed() const { return plan_.failed(); }
    void fail() { plan_.fail(); } // (the picture could not be read back)
    bool finished() const { return plan_.finished(); }

    // The replay's side: it steps a tick now, and after each tick stepped() captures its sound (a tick's share of
    // Mp4Writer::kAudioRate, from the tick count so it never drifts; taken whether kept or not, so the music moves on as it
    // is captured) and plans its renders.
    bool want_step() const { return plan_.want_step(); }
    void stepped(AudioEngine& audio, bool at_end);

    // The renders: begin_frame at each app frame's drawing (how many it may draw: doubled while app frames take under
    // kFrameMs, halved past twice that, from 1 to the samples), then next() until none, rendered() after each.
    static constexpr double kFrameMs = 40;
    int begin_frame();
    std::optional<Render> next() { return plan_.next(); }
    void rendered(const Render& r, bool env_ok = true) { plan_.rendered(r, env_ok); }
    // Memory to read the frame's picture into: an earlier frame's where there is one (PNG frames).
    std::vector<u32> frame_buffer() { return png_.frame_buffer(); }
    // The frame's picture (read back after a Render with ends_frame): written. False: it failed (the export ends).
    bool push_frame(std::vector<u32> rgba, int width, int height);

    // Circle or Start, or a tap on Stop: stop it.
    bool stop_asked(const MenuInput& m, std::span<const PointerInput::Action> pointer) const;
    // Ends it: the MP4 closed (a playable video of the frames so far), or the PNG frames' README written. The message to show.
    std::string finish(bool stopped);
    // Ends it before any frame (the replay could not be played again): the output closed and removed. The message to show.
    std::string discard();
    // The progress panel along the bottom with a dedicated Stop button.
    void render_panel(Ui& ui, bool touch) const;
    // The preview's rectangle in `screen`: the video's shape, as large as fits above the progress panel, in the middle.
    SDL_FRect preview_rect(const SDL_FRect& screen) const;
    // The video's file (an .mp4) or the PNG frames' folder.
    std::string output_path() const { return use_mp4_ ? path_ + ".mp4" : path_ + "/"; }

private:
    VideoExportPlan plan_;
    std::string path_, title_, error_;
    PngStreamWriter png_;
    Mp4Writer mp4_;
    WavWriter wav_;
    bool use_mp4_ = false;
    u64 ticks_ = 0; // ticks stepped (their sound captured)
    int batch_ = 1;
    u64 start_ns_ = 0, last_frame_ns_ = 0, push_ns_ = 0;
    mutable UiRect stop_{};
};

} // namespace gt3r
