#pragma once

// A course's weather (formats/course/course_weather.h, a mod course's [weather]): effects drawn and played over the
// race that the disc's courses do not have. Visual and audio only: nothing here reaches the cars or the race's steps.
//
// - Rain: streaks falling through a box of air around each view's camera (Rain), drawn after the scene with its depth
//   (hidden behind the cars and the scenery), slanted by the camera's own movement.
// - Lightning: flashes at times drawn from a seed (LightningSchedule): the course's label, so every run, its replay and
//   its photos show the same flashes at the same moments of the run's clock. Each flash brightens the whole picture,
//   the sky most (add_weather_overlay), and its thunder follows a few seconds later (WeatherSound).
// - Darkness: the picture darkened by a share, under the lamps' glows (add_weather_overlay).
//
// [video] weather_effects (render/video_settings.h) chooses how much is shown: Full, Reduced (fewer streaks) or Off.

#include "audio/voice_mixer.h"
#include "base/bytes.h"
#include "formats/course/course_weather.h"
#include "render/gpu_model.h"
#include "render/math3d.h"
#include "render/screen_batch.h"
#include "render/view3d.h"
#include "scene/model.h"

#include <memory>
#include <string_view>
#include <vector>

namespace gt3r::race {

// The seed of a course's weather: its label's FNV-1a hash.
u32 weather_seed(std::string_view label);

// One lightning strike: a flash of one to three pulses and the thunder after it.
struct LightningStrike {
    double t = 0;         // the first pulse (seconds on the run's clock)
    float strength = 1;   // the first pulse's brightness, 0.55..1
    int pulses = 1;       // 1..3
    float gap[2] = {};    // seconds from one pulse to the next
    float thunder = 3;    // seconds from the flash to its thunder, 1..6 (the weaker the flash, the farther)
};

// The strikes of a seed, in order: the first 4 to 10 s into the run, then one every 8 to 22 s.
class LightningSchedule {
public:
    explicit LightningSchedule(u32 seed = 0) : seed_(seed) {}
    u32 seed() const { return seed_; }
    // Strike k (made as it is first asked for).
    const LightningStrike& strike(size_t k);
    // The flash's brightness at `t`, 0..1: each pulse rises in 20 ms and dies away in about 70 ms.
    float flash(double t);
    // The strikes whose thunder starts in (from, to], in order: their indices.
    std::vector<size_t> thunder_between(double from, double to);

private:
    u32 seed_;
    std::vector<LightningStrike> strikes_;
};

// The falling rain of one or more views. Each streak keeps its place in the world (a lattice repeating every 24 m
// across and 12 m up), so the rain does not move with the camera.
class Rain {
public:
    static constexpr size_t kFull = 4000, kReduced = 2400; // streaks at rain 1 (Full, Reduced)
    bool load(render::GpuContext& ctx, size_t max_streaks);
    bool loaded() const { return gpu_ != nullptr; }
    size_t capacity() const { return max_; }
    struct View {
        render::Vec3 eye, right, forward; // the camera
        render::Vec3 velocity;           // the camera's velocity (m/s): the streaks slant against it
        float proj_x = 1.5f;             // the projection's x scale (1 / tan of half the horizontal field of view)
        float pixels_across = 1280;      // the picture's width in pixels
    };
    // Writes the streaks of `amount` (0..1 of the capacity) at time `t` (seconds) seen from `v`, brighter by `flash`
    // (0..1), and appends the item (DrawItem::late). Nothing when amount is 0.
    void add_items(std::vector<render::DrawItem>& items, const View& v, double t, float amount, float flash);
    // The streaks drawn by the last add_items.
    size_t drawn() const { return drawn_; }

private:
    size_t max_ = 0, drawn_ = 0;
    std::vector<scene::Vertex> verts_;
    std::unique_ptr<render::GpuModel> gpu_;
};

// The picture's darkness and a flash over it, in `b`'s rectangle (DrawOptions::overlay, before the glare and the lamp
// glows so they shine through): a black layer at `darkness` (lifted while a flash lasts), then the flash added, white
// with a little blue, strongest at the top (the sky).
void add_weather_overlay(render::ScreenBatch& b, float darkness, float flash);
// The same with the 2D renderer, over a picture already drawn (a VR eye's).
void draw_weather_overlay(SDL_Renderer* r, const SDL_FRect& rect, float darkness, float flash);

// The rain's hiss and the thunder, made in the game (filtered noise) rather than taken from a disc.
class WeatherSound {
public:
    // Makes the sounds for `w` (none when it has neither rain nor lightning).
    void load(const course::CourseWeather& w);
    bool loaded() const { return rain_ || thunder_; }
    // Each frame: the rain's loop on while `on` at `gain`; thunder for strikes in `thunder` (gain 0..1 each).
    void update(VoiceMixer& mixer, bool on, float rain_gain, const std::vector<float>& thunder);
    void stop(VoiceMixer& mixer);

    // The PCM (s16, 22,050 Hz) the sounds are made from: a loop of rain, a peal of thunder (tests, tools).
    static std::vector<s16> rain_pcm();
    static std::vector<s16> thunder_pcm();

private:
    std::shared_ptr<const Bytes> rain_, thunder_;
    VoiceId rain_voice_;
    u32 thunders_ = 0; // thunders played (their pitch varies by count)
};

} // namespace gt3r::race
