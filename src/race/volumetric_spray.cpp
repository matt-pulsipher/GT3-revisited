#include "race/volumetric_spray.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace gt3r::race {

namespace {

float rdf(ByteSpan d, size_t o) {
    u32 v = rd32(d, o);
    float f = 0.0f;
    std::memcpy(&f, &v, 4);
    return f;
}

int class_of(int s) {
    if (s == 2) return 1;
    if (s == 3) return 2;
    if (s == 4) return 3;
    if (s == 5) return 4;
    if (s == 6 || s >= 12) return 5;
    return 0;
}

} // namespace

bool VolumetricSpray::load(ByteSpan e) {
    clear();
    loaded_ = false;
    if (e.size() < 0x920 || std::memcmp(e.data(), "Env0", 4) != 0) return false;
    for (size_t c = 0; c < 6; ++c) {
        const size_t o = 0x4D0 + 0x44 * c;
        Class& k = classes_[c];
        for (int i = 0; i < 3; ++i) k.rgb[i] = std::clamp(rdf(e, o + 4 * size_t(i)), 0.05f, 1.0f);
        k.opacity = rdf(e, o + 0x0C);
    }
    shade_floor_ = std::clamp(rdf(e, 0x910), 0.20f, 0.85f);
    loaded_ = true;
    return true;
}

void VolumetricSpray::clear() {
    for (CarSlot& c : cars_) {
        c.active = false;
        c.prev_valid.fill(false);
        for (WheelSlot& w : c.wheels) w.active = false;
        c.left_load = c.right_load = c.max_int = 0.0f;
    }
    pending_dt_ = 0.0f;
    reset_pending_ = true;
}

void VolumetricSpray::begin_step() {
    for (CarSlot& c : cars_) {
        c.active = false;
        for (WheelSlot& w : c.wheels) w.active = false;
        c.left_load = c.right_load = c.max_int = 0.0f;
        c.dominant_kind = 0.0f;
    }
}

void VolumetricSpray::set_car(size_t car_idx, const render::Vec3& center, const render::Vec3& velocity,
                              const render::Vec3& right, const render::Vec3& up, const render::Vec3& forward,
                              const render::Vec3& half_extents, float ground_y) {
    if (!loaded_ || car_idx >= kMaxCars) return;
    CarSlot& c = cars_[car_idx];
    c.active = true;
    c.data.center = center;
    c.data.velocity = velocity;
    c.data.speed = render::length(velocity);
    c.data.right = right;
    c.data.up = up;
    c.data.forward = forward;
    c.data.half_w = std::clamp(half_extents.x, 0.65f, 1.25f);
    c.data.half_h = std::clamp(half_extents.y, 0.45f, 1.05f);
    c.data.half_l = std::clamp(half_extents.z, 1.40f, 3.00f);
    c.data.ground_y = ground_y;
    c.data.wake_intensity = 0.0f;
    c.data.load_bias = 0.0f;
}

bool VolumetricSpray::throws_spray(int surface_index) const {
    const int cls = class_of(surface_index);
    return loaded_ && cls != 0 && classes_[size_t(cls)].opacity >= 0.01f;
}

void VolumetricSpray::set_wheel(size_t car_idx, int wheel_idx, const render::Vec3& contact, const render::Vec3& car_vel,
                                const render::Vec3& wheel_fwd, const render::Vec3& wheel_right, float tire_radius,
                                float spin_speed, float slip_speed, float slip_angle, float susp_travel,
                                int surface_index, float intensity, float road_light) {
    if (!loaded_ || car_idx >= kMaxCars || wheel_idx < 0 || wheel_idx >= 4) return;
    CarSlot& c = cars_[car_idx];
    const int cls = class_of(surface_index);
    const Class& k = classes_[size_t(cls)];
    // Snow: a white kind (every channel above 0.95 on the snow courses); dirt kinds are darker or tinted, even the
    // pale ones (0.80 0.79 0.78, 0.90 0.85 0.73). The last kind is water, or snow where the course makes it white.
    const bool is_snow = cls >= 1 && std::min({k.rgb[0], k.rgb[1], k.rgb[2]}) > 0.95f;
    const bool is_wet = cls == 5 && !is_snow;
    const bool is_rear = (wheel_idx >= 2);
    const float side_sign = (wheel_idx & 1) ? 1.0f : -1.0f;
    const float car_spd = std::max(render::length(car_vel), spin_speed);

    render::Vec3 prev_p = contact;
    if (c.prev_valid[size_t(wheel_idx)]) {
        if (render::length(contact - c.prev_contact[size_t(wheel_idx)]) < 5.0f) {
            prev_p = c.prev_contact[size_t(wheel_idx)];
        }
    }
    c.prev_contact[size_t(wheel_idx)] = contact;
    c.prev_valid[size_t(wheel_idx)] = true;

    float eff_int = (k.opacity >= 0.01f) ? std::clamp(intensity, 0.0f, 1.0f) : 0.0f;
    if (is_wet && k.opacity >= 0.01f && car_spd > 4.5f) {
        // On a wet road the tires pick up water with speed alone, from 4.5 m/s (rear wheels more than front).
        const float spd_f = std::clamp((car_spd - 4.5f) / 42.0f, 0.0f, 1.0f);
        eff_int = std::max(eff_int, spd_f * (is_rear ? 1.0f : 0.62f));
    }

    // The wheel's load from its suspension travel (more when compressed); the car's sides' sums give its load_bias.
    const float load_factor = std::clamp(1.0f + susp_travel * 4.5f, 0.45f, 1.65f);
    if (side_sign < 0.0f) c.left_load += load_factor;
    else c.right_load += load_factor;

    const bool is_dirt = (cls >= 1 && cls <= 4) && !is_snow;
    const float surf_kind = is_wet ? 0.0f : (is_snow ? 1.0f : (is_dirt ? 2.0f : 3.0f));
    const float shade = shade_floor_ + (1.0f - shade_floor_) * std::clamp(road_light, 0.0f, 1.0f);

    if (eff_int > c.max_int) {
        c.max_int = eff_int;
        c.dominant_kind = surf_kind;
    }

    // The road's own kind keeps the tire smoke (throws_spray).
    if (surf_kind > 2.5f) return;
    if (eff_int <= 0.015f || car_spd <= 2.5f) return;

    WheelSlot& ws = c.wheels[size_t(wheel_idx)];
    ws.active = true;
    ws.data.contact = contact;
    ws.data.prev_contact = prev_p;
    ws.data.tire_radius = std::clamp(tire_radius, 0.22f, 0.48f);
    ws.data.spin_speed = spin_speed;
    ws.data.car_vel = car_vel;
    ws.data.slip_speed = slip_speed;
    ws.data.wheel_fwd = wheel_fwd;
    ws.data.wheel_right = wheel_right;
    ws.data.intensity = eff_int;
    ws.data.load_factor = load_factor;
    ws.data.surface_kind = surf_kind;
    ws.data.side_sign = side_sign;
    ws.data.is_rear = is_rear ? 1.0f : 0.0f;
    ws.data.road_light = road_light;
    ws.data.slip_angle = std::clamp(slip_angle, -0.8f, 0.8f);

    auto s2l = [](float c) { return std::pow(std::clamp(c, 0.0f, 1.0f), 2.2f); };
    const float lin_shade = std::clamp(s2l(shade), 0.30f, 1.0f);
    if (is_wet) {
        // Wet spray stays a light, nearly neutral gray whatever the course's color.
        ws.data.rgb[0] = s2l(std::clamp(k.rgb[0] * 0.35f + 0.60f, 0.78f, 0.96f)) * lin_shade;
        ws.data.rgb[1] = s2l(std::clamp(k.rgb[1] * 0.35f + 0.61f, 0.80f, 0.97f)) * lin_shade;
        ws.data.rgb[2] = s2l(std::clamp(k.rgb[2] * 0.35f + 0.63f, 0.83f, 1.00f)) * lin_shade;
    } else if (is_snow) {
        ws.data.rgb[0] = s2l(std::clamp(k.rgb[0] * 0.40f + 0.58f, 0.90f, 1.00f)) * (0.72f + 0.28f * lin_shade);
        ws.data.rgb[1] = s2l(std::clamp(k.rgb[1] * 0.40f + 0.59f, 0.92f, 1.00f)) * (0.72f + 0.28f * lin_shade);
        ws.data.rgb[2] = s2l(std::clamp(k.rgb[2] * 0.40f + 0.60f, 0.94f, 1.00f)) * (0.72f + 0.28f * lin_shade);
    } else if (is_dirt) {
        // Dirt and dust keep the course's color, made linear.
        for (int j = 0; j < 3; ++j) ws.data.rgb[j] = s2l(k.rgb[j]) * lin_shade;
    } else {
        for (int j = 0; j < 3; ++j) ws.data.rgb[j] = s2l(std::clamp(k.rgb[j] * 0.88f + 0.12f, 0.55f, 0.96f)) * lin_shade;
    }
}

void VolumetricSpray::end_step(double dt) {
    if (!loaded_) return;
    for (CarSlot& c : cars_) {
        if (!c.active) continue;
        c.data.wake_intensity = c.max_int;
        c.data.surface_kind = c.dominant_kind;
        const float sum_load = c.left_load + c.right_load;
        c.data.load_bias = (sum_load > 0.1f) ? std::clamp((c.right_load - c.left_load) / sum_load, -1.0f, 1.0f) : 0.0f;
    }
    pending_dt_ = std::min(pending_dt_ + float(std::max(dt, 0.0)), 0.04f);
}

void VolumetricSpray::build_frame(const render::Vec3& focus_pos, bool has_focus, render::CinemaFluidFrame& out) {
    out = render::CinemaFluidFrame{};
    if (!loaded_) return;
    out.focus_pos = focus_pos;
    out.has_focus = has_focus;
    out.reset = reset_pending_;
    out.sim_dt = pending_dt_;
    reset_pending_ = false;
    pending_dt_ = 0.0f;

    std::vector<std::pair<float, size_t>> order;
    order.reserve(kMaxCars);
    for (size_t i = 0; i < kMaxCars; ++i) {
        if (!cars_[i].active) continue;
        const render::Vec3 d = cars_[i].data.center - focus_pos;
        order.emplace_back(render::dot(d, d), i);
    }
    std::sort(order.begin(), order.end());

    const int nc = std::min(int(order.size()), render::CinemaFluidFrame::kMaxCars);
    out.car_count = nc;
    for (int i = 0; i < nc; ++i) {
        const CarSlot& c = cars_[order[size_t(i)].second];
        out.cars[i] = c.data;
        for (int w = 0; w < 4; ++w) {
            if (!c.wheels[size_t(w)].active) continue;
            if (out.wheel_count < render::CinemaFluidFrame::kMaxWheels) {
                out.wheels[out.wheel_count] = c.wheels[size_t(w)].data;
                out.wheels[out.wheel_count].car_slot = i;
                ++out.wheel_count;
            }
        }
    }
}

} // namespace gt3r::race
