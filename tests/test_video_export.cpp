// The video export (app/video_export.h): its saved choices, and the recording's plan of renders across the replay's ticks
// (no output: the planner alone, as a game's race screen drives it).

#include "test_framework.h"

#include "app/video_export.h"
#include "base/config.h"

#include <cmath>

using namespace gt3r;
using namespace gt3r::video_export;

TEST(video_export_saved_shutter) {
    for (int c : kShutterChoices) CHECK(saved_shutter(c) == c);
    CHECK(saved_shutter(0) == 0);     // no motion blur stays no motion blur
    CHECK(saved_shutter(135) == 90);  // (offered before: 90 and 180 tie, the smaller)
    CHECK(saved_shutter(-20) == 0);
    CHECK(saved_shutter(1000) == 360);
}

TEST(video_export_saved_height) {
    for (int h : kHeights) CHECK(saved_height(h) == h);
    CHECK(saved_height(360) == 480); // (offered before 480p)
    CHECK(saved_height(448) == 1080);
    CHECK(saved_height(0) == 1080);
    CHECK(saved_height(0, 720) == 720); // (a game's own default)
}

TEST(video_export_frames) {
    CHECK(ticks_per_frame(60, 30) == 2 && ticks_per_frame(60, 60) == 1 && ticks_per_frame(59.94, 30) == 2);
    CHECK(frame_count(0, 2) == 0);
    CHECK(frame_count(600, 2) == 300);
    CHECK(frame_count(601, 2) == 301); // (the replay's end ends the frame it falls in)
    CHECK(clock_text(62) == "1:02" && clock_text(3723) == "1:02:03");
}

TEST(video_export_settings_kept) {
    IniDocument c;
    VideoExportSettings d;
    d.height = 720, d.samples = 32, d.shutter = 360, d.reflections = 8;
    const std::string cams[] = {"Normal", "Dive"};
    // Nothing saved: the game's defaults.
    VideoExportSettings s = VideoExportSettings::load(c, d, cams);
    CHECK(s.height == 720 && s.samples == 32 && s.shutter == 360 && s.reflections == 8 && s.camera == 0 && s.mp4 && s.sound);
    // Saved and read back.
    s.height = 2160, s.wide = false, s.fps = 60, s.shutter = 45, s.samples = 8, s.reflections = 16, s.music = false, s.camera = 1;
    s.mp4 = false;
    s.save(c, cams);
    CHECK(c.get("video_export", "replay_camera").value_or("") == "dive");
    const VideoExportSettings r = VideoExportSettings::load(c, d, cams);
    CHECK(r.height == 2160 && !r.wide && r.fps == 60 && r.shutter == 45 && r.samples == 8 && r.reflections == 16 && !r.music &&
          r.camera == 1 && !r.mp4);
    CHECK(r.width() == 2880);
    // Values not offered: the defaults (a height and an angle offered before: the nearest).
    c.set("video_export", "samples", "12");
    c.set("video_export", "reflections", "5");
    c.set("video_export", "height", "360");
    c.set("video_export", "shutter", "135");
    c.set("video_export", "fps", "25");
    const VideoExportSettings b = VideoExportSettings::load(c, d, cams);
    CHECK(b.samples == 32 && b.reflections == 8 && b.height == 480 && b.shutter == 90 && b.fps == 30);
    // A game without camera choices: the first.
    CHECK(VideoExportSettings::load(c, d).camera == 0);
}

namespace {
// A recording's plan, as a race screen runs it, without an output: the replay stepped a tick whenever want_step, each app
// frame's renders drawn, each frame "read back" at its end. The renders' times on the replay's clock (ticks from its start)
// in the order drawn, and the frames written.
struct Plan {
    std::vector<double> times;     // each Add render's time on the replay's clock
    std::vector<int> per_frame;    // renders in each frame written
    std::vector<int> resets;       // the renders that emptied the mean first
    int previews_shown = 0;        // Show renders (the last frame's mean kept)
    int max_waiting = 0;           // renders drawn between GPU waits (across app frames: the GPU still holds the last one's)
    std::vector<bool> env;         // each Add render: its reflection map built
    std::vector<float> env_t;      // ... and when (on the replay's clock)
    int frames = 0;
    bool finished = false;
};

Plan run_plan(int fps, int shutter, int samples, int reflections, u64 ticks, int batch = 5, int steps = 8) {
    Plan p;
    VideoExportSettings s;
    s.fps = fps, s.shutter = shutter, s.samples = samples, s.reflections = reflections;
    VideoExportPlan e;
    e.start(s, 60, ticks);
    u64 tick = 0;
    int in_frame = 0, since_wait = 0;
    for (int app_frame = 0; app_frame < 100000 && !e.finished() && !e.failed(); ++app_frame) {
        for (int i = 0; i < steps && e.want_step(); ++i) {
            ++tick;
            e.stepped(tick >= ticks);
        }
        e.begin_frame(batch);
        while (const std::optional<VideoExportPlan::Render> r = e.next()) {
            if (r->mode == render::DrawOptions::Accumulate::Add) {
                CHECK(r->sample.t >= -1.0f && r->sample.t <= 0.0f);
                p.times.push_back(double(tick) + r->sample.t);
                if (r->reset_first) p.resets.push_back(int(p.times.size()) - 1);
                p.env.push_back(r->env);
                p.env_t.push_back(r->env ? float(tick) + r->env_t : 0);
                ++in_frame;
                p.max_waiting = std::max(p.max_waiting, ++since_wait);
                if (r->wait_gpu) since_wait = 0;
            } else if (r->mode == render::DrawOptions::Accumulate::Show) {
                ++p.previews_shown;
            }
            e.rendered(*r);
            if (r->ends_frame) {
                p.per_frame.push_back(in_frame);
                in_frame = 0;
                e.frame_written();
            }
        }
    }
    p.frames = int(e.frames());
    p.finished = e.finished();
    return p;
}
} // namespace

// Every frame gets all its renders, in time order, each in the tick its time falls in, inside the frame's shutter (opening at
// the frame's start, the time its sound starts at; at the replay's end, no later than that).
TEST(video_export_plan_frames) {
    for (int fps : {30, 60})
        for (int shutter : {0, 90, 180, 360})
            for (int samples : {8, 16, 64}) {
                const u64 ticks = 61;
                const int k = 60 / fps;
                const Plan p = run_plan(fps, shutter, samples, 4, ticks);
                CHECK(p.finished);
                CHECK(p.frames == int(frame_count(ticks, k)));
                CHECK(int(p.per_frame.size()) == p.frames);
                for (int n : p.per_frame) CHECK(n == samples);
                const float open = float(shutter) / 360.0f * float(k);
                for (size_t i = 0; i < p.times.size(); ++i) {
                    const int frame = int(i) / samples;
                    const double start = double(frame * k), end = std::min(double(ticks), start + double(open));
                    CHECK(p.times[i] >= start - 1e-6);
                    CHECK(p.times[i] <= end + 1e-6);
                    if (i % size_t(samples)) CHECK(p.times[i] >= p.times[i - 1] - 1e-6); // (in time order)
                }
                // Each frame's first render empties the mean (the last frame's shown until then).
                CHECK(int(p.resets.size()) == p.frames);
                for (size_t f = 0; f < p.resets.size(); ++f) CHECK(p.resets[f] == int(f) * samples);
            }
}

// A shutter under 360 degrees at 30 fps: the frame's last tick has no renders, and (stepped a tick an app frame) shows the
// frame's mean, the mean emptied only as the next frame's first render is added; the frame's renders all in its first tick,
// none in the tick before the frame (whose end is the frame's start).
TEST(video_export_plan_empty_ticks) {
    const Plan p = run_plan(30, 180, 16, 4, 20, 16, 1);
    CHECK(p.frames == 10);
    CHECK(int(p.resets.size()) == 10);
    CHECK(p.previews_shown > 0);
    for (size_t i = 0; i < p.times.size(); ++i) {
        const double start = double(i / 16 * 2);
        CHECK(p.times[i] >= start - 1e-6 && p.times[i] <= start + 1.0 + 1e-6); // (the frame's first tick)
    }
    // At 0 degrees every render is the frame's start, drawn at its first tick's start.
    const Plan z = run_plan(30, 0, 8, 4, 6, 8, 1);
    CHECK(z.frames == 3);
    for (size_t i = 0; i < z.times.size(); ++i) CHECK(std::fabs(z.times[i] - double(i / 8 * 2)) < 1e-6);
}

// A replay that is not a whole number of frames: its last frame's renders before the replay's end keep their times, the
// ones past it at its last instant (30 fps, 360 degrees, 61 ticks: the last frame from tick 60, half its renders past 61).
TEST(video_export_plan_replay_end) {
    for (int samples : {16, 64}) {
        const Plan p = run_plan(30, 360, samples, 4, 61);
        CHECK(p.finished && p.frames == 31 && p.per_frame.back() == samples);
        int at_end = 0, before = 0;
        for (size_t i = size_t(30 * samples); i < p.times.size(); ++i) {
            CHECK(p.times[i] >= 60.0 - 1e-6 && p.times[i] <= 61.0 + 1e-6);
            if (p.times[i] >= 61.0 - 1e-6) ++at_end;
            else if (p.times[i] > 60.0 + 1e-6) ++before;
        }
        CHECK(at_end >= samples / 2 - 1 && at_end <= samples / 2 + 1);
        CHECK(before >= samples / 2 - 2); // (spread across the tick, not gathered at one instant)
    }
}

// At most kQueued renders between waits for the GPU, across app frames too; the reflection map built `reflections` times a
// frame.
TEST(video_export_plan_gpu_and_reflections) {
    for (int batch : {1, 3, 5, 7}) CHECK(run_plan(30, 360, 64, 8, 12, batch).max_waiting <= VideoExportPlan::kQueued);
    const Plan p = run_plan(30, 360, 64, 8, 12);
    CHECK(p.max_waiting <= VideoExportPlan::kQueued);
    int built = 0;
    for (size_t i = 0; i < 64; ++i) built += p.env[i] ? 1 : 0;
    CHECK(built == 8);
    for (size_t i = 0; i < p.env.size(); ++i)
        if (p.env[i]) CHECK(p.env_t[i] <= float(p.times[i]) + 1.0f + 1e-4f);
}
