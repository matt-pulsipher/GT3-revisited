#include "race/weather.h"

#include "formats/ps_adpcm.h"

#include <algorithm>
#include <cmath>

namespace gt3r::race {

namespace {

// A well-mixed 32-bit hash of (seed, a, b).
u32 mix(u32 seed, u32 a, u32 b = 0) {
    u32 h = seed ^ (a * 0x9E3779B1u) ^ (b * 0x85EBCA77u);
    h ^= h >> 16, h *= 0x7FEB352Du;
    h ^= h >> 15, h *= 0x846CA68Bu;
    h ^= h >> 16;
    return h;
}
float unit(u32 h) { return float(h >> 8) / 16777216.0f; }

// A pulse of a flash `dt` seconds after it starts: up in 20 ms, then away with a 70 ms time constant.
float pulse(double dt) {
    if (dt < 0) return 0;
    if (dt < 0.02) return float(dt / 0.02);
    return float(std::exp(-(dt - 0.02) / 0.07));
}

float positive_mod(float x, float m) {
    const float r = std::fmod(x, m);
    return r < 0 ? r + m : r;
}

u8 loop_flags(size_t f, size_t n) { return f == n - 1 ? 0x03 : f == 1 ? 0x04 : 0; } // end | repeat; loop start
u8 once_flags(size_t f, size_t n) { return f == n - 1 ? 0x01 : 0; }                   // end

constexpr u16 kPitch22k = 0x0800; // 22,050 Hz in the voices' units (0x1000 = 44.1 kHz)

} // namespace

u32 weather_seed(std::string_view label) {
    u32 h = 0x811C9DC5u;
    for (char c : label) h = (h ^ u8(c)) * 0x01000193u;
    return h;
}

const LightningStrike& LightningSchedule::strike(size_t k) {
    while (strikes_.size() <= k) {
        const size_t n = strikes_.size();
        const u32 i = u32(n);
        LightningStrike s;
        s.t = n == 0 ? 4.0 + 6.0 * unit(mix(seed_, i, 1)) : strikes_.back().t + 8.0 + 14.0 * unit(mix(seed_, i, 1));
        s.strength = 0.55f + 0.45f * unit(mix(seed_, i, 2));
        s.pulses = 1 + int(unit(mix(seed_, i, 3)) * 3.0f);
        s.gap[0] = 0.08f + 0.14f * unit(mix(seed_, i, 4));
        s.gap[1] = 0.06f + 0.18f * unit(mix(seed_, i, 5));
        s.thunder = 1.0f + 5.0f * (1.0f - s.strength) / 0.45f * (0.6f + 0.4f * unit(mix(seed_, i, 6)));
        strikes_.push_back(s);
    }
    return strikes_[k];
}

float LightningSchedule::flash(double t) {
    if (t < 0) return 0;
    float out = 0;
    for (size_t k = 0;; ++k) {
        const LightningStrike& s = strike(k);
        if (s.t > t) break;
        if (t - s.t > 1.5) continue;
        double at = s.t;
        float b = s.strength;
        for (int p = 0; p < s.pulses; ++p) {
            out = std::max(out, b * pulse(t - at));
            if (p < 2) at += s.gap[p];
            b *= 0.75f;
        }
    }
    return std::min(out, 1.0f);
}

std::vector<size_t> LightningSchedule::thunder_between(double from, double to) {
    std::vector<size_t> out;
    for (size_t k = 0;; ++k) {
        const LightningStrike& s = strike(k);
        if (s.t > to) break;
        const double at = s.t + s.thunder;
        if (at > from && at <= to) out.push_back(k);
    }
    return out;
}

bool Rain::load(render::GpuContext& ctx, size_t max_streaks) {
    gpu_.reset();
    max_ = max_streaks;
    if (max_ == 0) return false;
    scene::Model m;
    m.name = "rain";
    scene::Mesh mesh;
    mesh.name = "streaks";
    mesh.vertices.resize(max_ * 4);
    for (size_t i = 0; i < mesh.vertices.size(); ++i) {
        mesh.vertices[i].pos[0] = (i & 1) ? 5000.0f : -5000.0f; // (bounds that never cull the item)
        mesh.vertices[i].normal[1] = 1;
    }
    for (u32 q = 0; q < u32(max_); ++q) {
        const u32 b = q * 4;
        mesh.indices.insert(mesh.indices.end(), {b, b + 1, b + 2, b, b + 2, b + 3});
    }
    scene::Primitive p;
    p.index_count = u32(mesh.indices.size());
    p.flags = scene::kAlphaBlend | scene::kUnlit | scene::kNoDepthWrite | scene::kDoubleSided;
    mesh.primitives.push_back(p);
    m.meshes.push_back(std::move(mesh));
    m.compute_bounds();
    verts_ = m.meshes[0].vertices;
    gpu_ = std::make_unique<render::GpuModel>(ctx, m);
    return true;
}

void Rain::add_items(std::vector<render::DrawItem>& items, const View& v, double t, float amount, float flash) {
    drawn_ = 0;
    if (!gpu_ || amount <= 0) return;
    using render::Vec3;
    constexpr float kAcross = 24.0f, kUp = 12.0f; // the lattice's repeat
    constexpr float kNear = 1.0f, kFar = 13.0f;   // streaks nearer than kNear are left out; they fade out to kFar
    const size_t n = std::min(max_, size_t(std::lround(double(max_) * std::clamp(amount, 0.0f, 1.0f))));
    const Vec3 fwd = render::normalize(v.forward);
    // The air's movement seen from the camera: the fall, less part of the camera's own speed (at most 40 m/s of it).
    Vec3 cam = v.velocity;
    if (const float s = render::length(cam); s > 40.0f) cam = cam * (40.0f / s);
    // A pixel's width at 1 m: the streaks are kept about a pixel and a half wide at any distance.
    const float pixel = 2.0f / (std::max(v.proj_x, 0.1f) * std::max(v.pixels_across, 64.0f));
    const float bright = std::clamp(0.45f + 0.25f * flash, 0.0f, 1.0f);
    const u32 rgb = u32(190 + 60 * flash) | u32(200 + 55 * flash) << 8 | u32(215 + 40 * flash) << 16;
    std::fill(verts_.begin(), verts_.end(), scene::Vertex{});
    const Vec3 lo{v.eye.x - 0.5f * kAcross, v.eye.y - 0.5f * kUp, v.eye.z - 0.5f * kAcross};
    size_t q = 0;
    for (size_t i = 0; i < n; ++i) {
        const u32 h = mix(0x5241494Eu, u32(i));
        const float speed = 7.5f + 2.5f * unit(mix(h, 1));
        Vec3 p;
        p.x = lo.x + positive_mod(unit(mix(h, 2)) * kAcross - lo.x, kAcross);
        p.z = lo.z + positive_mod(unit(mix(h, 3)) * kAcross - lo.z, kAcross);
        p.y = lo.y + positive_mod(unit(mix(h, 4)) * kUp - float(std::fmod(double(speed) * t, double(kUp))) - lo.y, kUp);
        const Vec3 to = p - v.eye;
        const float depth = render::dot(to, fwd);
        if (depth < kNear) continue; // (behind the camera, or too near)
        const float d = render::length(to);
        if (d > kFar) continue;
        Vec3 dir = Vec3{0, -speed, 0} - cam * 0.6f;
        const float len = std::clamp(render::length(dir) * 0.045f, 0.35f, 2.2f);
        dir = render::normalize(dir);
        Vec3 side = render::cross(dir, to);
        if (render::length(side) < 1e-4f) continue; // (looking along the streak)
        const float width = std::max(0.004f, 1.5f * pixel * d);
        side = render::normalize(side) * (0.5f * width);
        // Fainter as it is far (into the lattice's edge) and as it is wide (its light spread over more pixels).
        const float fade = std::clamp((kFar - d) / (0.4f * kFar), 0.0f, 1.0f);
        const float a = bright * fade * std::min(1.0f, 0.006f / width + 0.35f);
        const u32 tail = rgb, head = rgb | u32(std::clamp(a, 0.0f, 1.0f) * 255.0f) << 24;
        const Vec3 top = p, bottom = p + dir * len;
        const Vec3 corner[4] = {top - side, top + side, bottom + side, bottom - side};
        const u32 color[4] = {tail, tail, head, head};
        for (int c = 0; c < 4; ++c) {
            scene::Vertex& x = verts_[q * 4 + size_t(c)];
            x.pos[0] = corner[c].x, x.pos[1] = corner[c].y, x.pos[2] = corner[c].z;
            x.normal[1] = 1;
            x.color = color[c];
        }
        ++q;
    }
    drawn_ = q;
    if (q == 0) return;
    gpu_->update_vertices(verts_);
    render::DrawItem it{gpu_.get(), {}, 0};
    it.helper = true; // (never culled: the streaks move every frame)
    it.late = true;   // (after the scene, with its depth)
    items.push_back(it);
}

void add_weather_overlay(render::ScreenBatch& b, float darkness, float flash) {
    const float w = b.rect.w, h = b.rect.h;
    // A band across the picture from y0 to y1, its color `top` at y0 and `bottom` at y1.
    auto band = [&](float y0, float y1, const float top[4], const float bottom[4], render::BlendMode blend) {
        render::ScreenBatch::Vertex v[4];
        const float xs[4] = {0, w, w, 0}, ys[4] = {y0, y0, y1, y1};
        for (int i = 0; i < 4; ++i) {
            v[i].x = xs[i], v[i].y = ys[i];
            const float* c = i < 2 ? top : bottom;
            for (int k = 0; k < 4; ++k) v[i].rgba[k] = c[k];
        }
        const u32 idx[6] = {0, 1, 2, 0, 2, 3};
        b.add(nullptr, v, 4, idx, 6, 1, blend);
    };
    flash = std::clamp(flash, 0.0f, 1.0f);
    const float dark = std::clamp(darkness, 0.0f, 1.0f) * (1.0f - 0.7f * flash);
    if (dark > 0.001f) {
        const float c[4] = {0, 0, 0, dark};
        band(0, h, c, c, render::BlendMode::Alpha);
    }
    if (flash > 0.001f) { // (the sky lit most: strong at the top, fading to the middle, faint below)
        const float top[4] = {0.78f, 0.84f, 1.0f, 0.65f * flash}, mid[4] = {0.78f, 0.84f, 1.0f, 0.22f * flash},
                    low[4] = {0.78f, 0.84f, 1.0f, 0.10f * flash};
        band(0, 0.5f * h, top, mid, render::BlendMode::Additive);
        band(0.5f * h, h, mid, low, render::BlendMode::Additive);
    }
}

void draw_weather_overlay(SDL_Renderer* r, const SDL_FRect& rect, float darkness, float flash) {
    render::ScreenBatch b;
    b.rect = rect;
    add_weather_overlay(b, darkness, flash);
    if (!b.empty()) render::submit_2d(r, b);
}

std::vector<s16> WeatherSound::rain_pcm() {
    // Two seconds of rain at 22,050 Hz: noise without its lowest and highest parts (a hiss), with drops (short ticks
    // of brighter noise) scattered through it. The noise is made twice round so the loop's end runs into its start.
    constexpr size_t kLen = 44100;
    std::vector<float> buf(kLen, 0.0f);
    u32 r = 0x7261696Eu;
    auto noise = [&]() {
        r = r * 1664525u + 1013904223u;
        return float(int32_t(r)) / 2147483648.0f;
    };
    float lp = 0, lp2 = 0, hp = 0, prev = 0;
    for (int pass = 0; pass < 2; ++pass)
        for (size_t i = 0; i < kLen; ++i) {
            const float x = noise();
            lp += 0.45f * (x - lp);    // (about 3 kHz)
            lp2 += 0.45f * (lp - lp2);
            hp = 0.97f * (hp + lp2 - prev); // (about 100 Hz)
            prev = lp2;
            buf[i] = hp;
        }
    for (int drop = 0; drop < 700; ++drop) {
        r = r * 1664525u + 1013904223u;
        const size_t at = size_t(r >> 8) % kLen;
        const float g = 0.3f + 0.7f * (float(noise()) * 0.5f + 0.5f);
        for (size_t k = 0; k < 90; ++k) buf[(at + k) % kLen] += g * noise() * std::exp(-float(k) / 18.0f);
    }
    float peak = 1e-6f;
    for (float v : buf) peak = std::max(peak, std::fabs(v));
    std::vector<s16> out(PsAdpcmDecoder::kFrameSamples + kLen, 0); // (a leading silent frame)
    for (size_t i = 0; i < kLen; ++i) out[PsAdpcmDecoder::kFrameSamples + i] = s16(std::lround(buf[i] / peak * 24000.0f));
    return out;
}

std::vector<s16> WeatherSound::thunder_pcm() {
    // Five seconds at 22,050 Hz: deep noise (twice low-passed, about 150 Hz and 400 Hz), a crack of brighter noise at
    // the start, then a roll of swells that die away.
    constexpr size_t kLen = 22050 * 5;
    std::vector<float> buf(kLen, 0.0f);
    u32 r = 0x7468756Eu;
    auto noise = [&]() {
        r = r * 1664525u + 1013904223u;
        return float(int32_t(r)) / 2147483648.0f;
    };
    // The swells: four, at random times in the first 2.5 s.
    float swell_t[4], swell_g[4];
    for (int k = 0; k < 4; ++k) swell_t[k] = 0.1f + 2.4f * (noise() * 0.5f + 0.5f), swell_g[k] = 0.5f + 0.5f * (noise() * 0.5f + 0.5f);
    float a = 0, b = 0, c = 0, crack = 0;
    for (size_t i = 0; i < kLen; ++i) {
        const float t = float(i) / 22050.0f;
        const float x = noise();
        a += 0.042f * (x - a); // (about 150 Hz)
        b += 0.107f * (x - b); // (about 400 Hz)
        c += 0.6f * (x - c);
        crack += 0.3f * (c - crack);
        float env = 0.35f * std::exp(-t / 1.8f);
        for (int k = 0; k < 4; ++k) {
            const float d = t - swell_t[k];
            if (d > 0) env += swell_g[k] * (1.0f - std::exp(-d / 0.08f)) * std::exp(-d / 0.6f);
        }
        const float tail = t > 4.0f ? 1.0f - (t - 4.0f) : 1.0f; // (to silence by the end)
        buf[i] = (3.0f * a + 1.2f * b) * env * tail + 0.8f * crack * std::exp(-t / 0.12f);
    }
    float peak = 1e-6f;
    for (float v : buf) peak = std::max(peak, std::fabs(v));
    std::vector<s16> out(kLen, 0);
    for (size_t i = 0; i < kLen; ++i) out[i] = s16(std::lround(buf[i] / peak * 30000.0f));
    return out;
}

void WeatherSound::load(const course::CourseWeather& w) {
    rain_.reset(), thunder_.reset();
    if (w.rain > 0) {
        const std::vector<s16> pcm = rain_pcm();
        rain_ = std::make_shared<const Bytes>(ps_adpcm_encode(pcm.data(), pcm.size(), loop_flags));
    }
    if (w.lightning) {
        const std::vector<s16> pcm = thunder_pcm();
        thunder_ = std::make_shared<const Bytes>(ps_adpcm_encode(pcm.data(), pcm.size(), once_flags));
    }
}

void WeatherSound::update(VoiceMixer& mixer, bool on, float rain_gain, const std::vector<float>& thunder) {
    if (rain_) {
        const s16 vol = s16(std::clamp(rain_gain, 0.0f, 1.0f) * 0x3FFF);
        const bool play = on && vol > 0;
        if (play && !mixer.playing(rain_voice_)) {
            VoiceParams p;
            p.data = rain_;
            p.pitch = kPitch22k;
            p.vol_l = p.vol_r = vol;
            p.priority = 200;
            rain_voice_ = mixer.key_on(p);
        } else if (play) {
            mixer.set_volume(rain_voice_, vol, vol);
        } else if (rain_voice_.valid()) {
            mixer.key_off(rain_voice_);
            rain_voice_ = {};
        }
    }
    if (thunder_ && on)
        for (float g : thunder) {
            VoiceParams p;
            p.data = thunder_;
            // Each peal a little lower or higher than the last (0.85..1.1 of its pitch).
            static constexpr float kPitch[4] = {1.0f, 0.88f, 1.08f, 0.94f};
            p.pitch = u16(float(kPitch22k) * kPitch[thunders_++ % 4]);
            const s16 vol = s16(std::clamp(g, 0.0f, 1.0f) * 0x3FFF);
            p.vol_l = p.vol_r = vol;
            p.priority = 200;
            mixer.key_on(p);
        }
}

void WeatherSound::stop(VoiceMixer& mixer) {
    if (rain_voice_.valid()) mixer.stop(rain_voice_);
    rain_voice_ = {};
}

} // namespace gt3r::race
