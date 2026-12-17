#include "race/cinema_scene.h"

#include "base/config.h"
#include "render/view3d.h"

#include <algorithm>
#include <cmath>

namespace gt3r::race {

float motion_blur_amount(const IniDocument& config) {
    const std::string mb = to_lower(config.get("video", "motion_blur").value_or("light"));
    return mb == "off" ? 0.0f : mb == "full" ? 1.0f : 0.4f;
}

float upscale_share(const IniDocument& config) {
    const std::string w = to_lower(config.get("video", "upscaling").value_or("off"));
    return w == "quality" ? 0.67f : w == "balanced" ? 0.58f : w == "performance" || w == "ultra_performance" ? 0.5f : 1.0f;
}

RenderingPasses RenderingPasses::load(const IniDocument& config) {
    RenderingPasses p;
    const std::string ls = to_lower(config.get("video", "lighting_shading").value_or("original"));
    p.lighting = ls == "hdr" ? Lighting::Hdr : ls == "full" ? Lighting::Full : Lighting::Original;
    const std::string rt = to_lower(config.get("video", "ray_tracing").value_or("off"));
    p.ray_tracing = rt == "shadows" ? RayTracing::Shadows
                  : rt == "standard" ? RayTracing::Standard
                  : rt == "full" ? RayTracing::Full
                                 : RayTracing::Off;
    p.volumetric_spray = to_lower(config.get("video", "tire_spray").value_or("original")) == "volumetric";
    p.motion_blur = motion_blur_amount(config);
    p.temporal_aa = to_lower(config.get("video", "temporal_aa").value_or("on")) != "off";
    p.upscale = upscale_share(config);
    p.dlss = render::dlss::setting_from_words(config.get("video", "upscaler").value_or("temporal"),
                                              config.get("video", "upscaling").value_or("off"));
    p.fsr = render::fsr::setting_from_words(config.get("video", "upscaler").value_or("temporal"),
                                            config.get("video", "upscaling").value_or("off"));
    p.asr = render::asr::setting_from_words(config.get("video", "upscaler").value_or("temporal"),
                                            config.get("video", "upscaling").value_or("off"),
                                            config.get("video", "asr_preset").value_or("balanced"));
    return p;
}

void RenderingPasses::apply(render::CinemaOptions& c) const {
    c.tier1 = hdr();
    c.tier2 = c.tier3 = full();
    c.tier4 = volumetric_spray;
    c.motion_blur = full() && motion_blur > 0;
    c.motion_blur_amount = motion_blur;
    c.temporal_aa = full() && (temporal_aa || dlss.on || fsr.on || asr.on);
    c.dlss = full() && dlss.on;
    c.dlss_mode = dlss.mode;
    c.fsr = full() && fsr.on;
    c.fsr_mode = fsr.mode;
    c.asr = full() && asr.on;
    c.asr_mode = asr.mode, c.asr_preset = asr.preset;
    // The scene drawn smaller: at DLSS's or FSR's own share for its mode where it runs, else at the built-in upscaling's.
    c.upscale = c.dlss && render::dlss::available()  ? render::dlss::render_share(dlss.mode)
                : c.fsr && render::fsr::available() ? render::fsr::render_share(fsr.mode)
                : c.asr && render::asr::available() ? render::asr::render_share(asr.mode)
                : c.temporal_aa                      ? upscale
                                                     : 1.0f;
    c.rt_mode = rt_mode();
}

bool night_course(size_t lamp_count, bool night_flag, bool sun_enabled, const float diffuse[3], const float ambient[3]) {
    if (lamp_count > 20) return true;
    if (!night_flag) return false;
    const auto linear = [](float c) { return std::pow(std::clamp(c, 0.0f, 2.0f), 2.2f); };
    const auto luminance = [&](const float rgb[3]) {
        return 0.2126f * linear(rgb[0]) + 0.7152f * linear(rgb[1]) + 0.0722f * linear(rgb[2]);
    };
    return !sun_enabled || luminance(diffuse) + luminance(ambient) < 0.35f;
}

render::Vec3 sun_from_shadow_shear(const render::Vec3& shear) {
    return render::normalize(render::Vec3{-shear.x, 1.0f, -shear.z});
}

void add_car_lights(std::vector<render::CinemaLight>& out, const CarLights& car, bool night, bool wet_road, size_t max) {
    using render::Vec3;
    const Vec3 fwd = render::normalize(car.forward), up = render::normalize(car.up);
    const Vec3 aim = render::normalize(fwd - up * 0.015f); // (flat endurance beam reaching ~58 m & illuminating walls)
    const CarLampSet empty;
    const CarLampSet& lamps = car.lamps ? *car.lamps : empty;
    if ((night || (wet_road && car.lamps_on)) && out.size() + 2 <= max) {
        const float gain = night ? 16.5f : 4.5f, range = night ? 58.0f : 16.0f;
        auto beam = [&](const Vec3& at) {
            render::CinemaLight l;
            l.pos = car.body.transform_point(at) + fwd * 0.18f;
            l.range = range;
            l.dir = aim;
            l.cos_outer = 0.64f; // (about 50 degrees)
            l.cos_inner = 0.90f; // (about 26 degrees)
            l.rgb[0] = gain * 1.00f, l.rgb[1] = gain * 0.95f, l.rgb[2] = gain * 0.85f;
            l.volumetric = false;
            out.push_back(l);
        };
        if (lamps.head.size() >= 2) {
            // The outermost left and right headlamps (one beam a side on cars with four).
            size_t left = 0, right = 0;
            for (size_t k = 1; k < lamps.head.size(); ++k) {
                if (lamps.head[k].pos.x < lamps.head[left].pos.x) left = k;
                if (lamps.head[k].pos.x > lamps.head[right].pos.x) right = k;
            }
            beam(lamps.head[left].pos), beam(lamps.head[right].pos);
        } else {
            // Without two headlamps: two beams from the front of the model's bounds.
            const float y = car.bounds_min.y + (car.bounds_max.y - car.bounds_min.y) * 0.38f;
            const float x = (car.bounds_max.x - car.bounds_min.x) * 0.36f;
            beam({-x, y, car.bounds_min.z}), beam({x, y, car.bounds_min.z});
        }
    }
    // The red light behind the car: while braking at night or on a wet road, and at night a quarter of that from the
    // tail lamps.
    const float k = car.body_hidden ? 0.0f : car.braking && (night || wet_road) ? 1.0f : night ? 0.24f : 0.0f;
    if (k > 0.01f && out.size() < max) {
        Vec3 rear{0.0f, 0.65f, car.bounds_max.z};
        const std::vector<CarLampRecord>& list = !lamps.brake.empty() ? lamps.brake : lamps.tail;
        if (!list.empty()) {
            Vec3 sum{0, 0, 0};
            for (const CarLampRecord& r : list) sum = sum + r.pos;
            rear = sum * (1.0f / float(list.size()));
        }
        render::CinemaLight l;
        l.pos = car.body.transform_point(rear) - fwd * 0.18f;
        l.range = night ? (car.braking ? 14.0f : 7.5f) : 5.5f;
        l.dir = render::normalize(Vec3{0, 0, 0} - fwd - up * 0.12f); // (backward and down: none under the car)
        l.cos_outer = 0.10f; // (about 84 degrees)
        l.cos_inner = 0.50f;
        const float g = (night ? 18.0f : 4.5f) * k;
        l.rgb[0] = g * 1.00f, l.rgb[1] = g * 0.08f, l.rgb[2] = g * 0.03f;
        out.push_back(l);
    }
}

void add_course_lights(std::vector<render::CinemaLight>& out, const std::vector<LampGlows::WorldLamp>& lamps,
                       const render::Vec3& point, std::vector<std::pair<float, size_t>>& scratch, size_t max) {
    if (lamps.empty() || out.size() >= max) return;
    scratch.clear();
    for (size_t k = 0; k < lamps.size(); ++k) {
        const render::Vec3 d = lamps[k].pos - point;
        const float d2 = render::dot(d, d);
        if (d2 < 120.0f * 120.0f) scratch.emplace_back(d2, k);
    }
    const size_t n = std::min(max - out.size(), scratch.size());
    std::partial_sort(scratch.begin(), scratch.begin() + std::ptrdiff_t(n), scratch.end());
    for (size_t s = 0; s < n; ++s) {
        const LampGlows::WorldLamp& w = lamps[scratch[s].second];
        render::CinemaLight l;
        l.pos = w.pos;
        l.range = 28.0f;
        l.cos_outer = -2.0f; // (a point light)
        const float gain = 11.0f * std::clamp(w.intensity, 0.4f, 1.6f);
        // The lamp's own color. Its channels go past 1 (a tunnel's sodium lamp is 1.6 0.9 0.4): scaled down together, as
        // each cut at 1 turned orange into a greenish yellow. A pure yellow (4 4 0.15) takes the orange its halo's
        // picture gives it on the screen. Then from display to linear values, above a floor.
        float rgb[3] = {w.rgb[0], w.rgb[1], w.rgb[2]};
        const float top = std::max({rgb[0], rgb[1], rgb[2], 1.0f});
        for (float& c : rgb) c /= top;
        if (rgb[2] < 0.3f * rgb[0]) rgb[1] = std::min(rgb[1], 0.65f * rgb[0]);
        for (int i = 0; i < 3; ++i) l.rgb[i] = gain * std::pow(std::clamp(rgb[i], 0.12f, 1.0f), 1.5f);
        out.push_back(l);
    }
}

void mark_car_items(std::vector<render::DrawItem>& items, size_t first, size_t end, const render::Mat4& body,
                    const render::Mat4* prev_body) {
    const render::Mat4 delta = prev_body ? *prev_body * render::affine_inverse(body) : render::Mat4::identity();
    for (size_t k = first; k < end && k < items.size(); ++k) {
        items[k].cinema_class = 3;
        if (prev_body) items[k].prev_transform = delta * items[k].transform;
    }
}

} // namespace gt3r::race
