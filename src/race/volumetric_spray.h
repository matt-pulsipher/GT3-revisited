#pragma once

// The volumetric spray's input (CinemaOptions::tier4): the course's spray colors and opacities per surface class,
// from its Env0, and each physics tick the cars as moving boxes and their wheels (contact and its path since the last
// tick, spin, slip, slip angle, suspension travel, tire radius, surface), gathered into the CinemaFluidFrame that
// CinemaPass's fluid grid and GPU particles take. The particles live on the GPU only.

#include "base/bytes.h"
#include "render/cinema_pass.h"
#include "render/math3d.h"

#include <array>
#include <cstddef>

namespace gt3r::race {

class VolumetricSpray {
public:
    static constexpr size_t kMaxCars = 16;

    bool load(ByteSpan env0);
    bool loaded() const { return loaded_; }
    void clear();

    // Once per physics tick, before set_car() and set_wheel().
    void begin_step();

    // A car's box (an obstacle the fluid flows around) and its velocity, which drives its wake.
    void set_car(size_t car_idx, const render::Vec3& center, const render::Vec3& velocity,
                 const render::Vec3& right, const render::Vec3& up, const render::Vec3& forward,
                 const render::Vec3& half_extents, float ground_y);

    // A wheel's contact, spin, slip and suspension travel, from which the grid's tire jets and the particles start.
    void set_wheel(size_t car_idx, int wheel_idx, const render::Vec3& contact, const render::Vec3& car_vel,
                   const render::Vec3& wheel_fwd, const render::Vec3& wheel_right, float tire_radius,
                   float spin_speed, float slip_speed, float slip_angle, float susp_travel,
                   int surface_index, float intensity, float road_light);

    // Whether a wheel on this surface throws spray (water, snow or dust: a smoke kind other than the road's whose
    // opacity the course gives as 0.01 or more), as set_wheel() decides. A wheel that does not keeps the tire smoke.
    bool throws_spray(int surface_index) const;

    // Adds `dt` to the time the next build_frame() hands over (at most 0.04 s), so the fluid steps with the physics.
    void end_step(double dt);

    // The CinemaFluidFrame of the CinemaFluidFrame::kMaxCars active cars nearest `focus_pos`. Its sim_dt is the time
    // end_step added since the last call: 0 when paused or on a display frame without a physics tick.
    void build_frame(const render::Vec3& focus_pos, bool has_focus, render::CinemaFluidFrame& out);

private:
    struct Class {
        float rgb[3] = {0.86f, 0.88f, 0.92f};
        float opacity = 0.0f;
    };

    struct WheelSlot {
        bool active = false;
        render::CinemaFluidWheel data{};
    };

    struct CarSlot {
        bool active = false;
        render::CinemaFluidCar data{};
        std::array<WheelSlot, 4> wheels{};
        std::array<render::Vec3, 4> prev_contact{};
        std::array<bool, 4> prev_valid{};
        float left_load = 0.0f;
        float right_load = 0.0f;
        float max_int = 0.0f;
        float dominant_kind = 0.0f;
    };

    bool loaded_ = false;
    bool reset_pending_ = true;
    float pending_dt_ = 0.0f;
    std::array<Class, 6> classes_{};
    float shade_floor_ = 0.42f;
    std::array<CarSlot, kMaxCars> cars_{};
};

} // namespace gt3r::race
