#pragma once

// Cinema Tier 3 Fluid-Grid & GPU-Particle Spray Telemetry Collector:
//   Parses GT4's Env0 surface spray palette and packages moving car OBB obstacles + real WheelState telemetry
//   (spin_rate, slip_speed, slip_angle, steer, suspension load, tire_radius, sub-tick wheel path) into a compact
//   CinemaFluidFrame for the GPU 3D Toroidal Navier-Stokes Fluid Solver + 262,144 GPU Particle Engine!
// Zero CPU particle loops; Original mode keeps GT4's untouched TyreSmoke intact for live F8 A/B comparison.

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

    // Call once per physics tick before set_car() / set_wheel().
    void begin_step();

    // Records a car's moving OBB solid obstacle + aero wake frame.
    void set_car(size_t car_idx, const render::Vec3& center, const render::Vec3& velocity,
                 const render::Vec3& right, const render::Vec3& up, const render::Vec3& forward,
                 const render::Vec3& half_extents, float ground_y);

    // Records a wheel's real contact, spin, slip, steer, and suspension load for fluid tire-jet & GPU particle spawning.
    void set_wheel(size_t car_idx, int wheel_idx, const render::Vec3& contact, const render::Vec3& car_vel,
                   const render::Vec3& wheel_fwd, const render::Vec3& wheel_right, float tire_radius,
                   float spin_speed, float slip_speed, float slip_angle, float susp_travel,
                   int surface_index, float intensity, float road_light);

    // Advances accumulated simulation time (consumed on next build_frame() so GPU fluid ticks lock to physics!).
    void end_step(double dt);

    // Builds the compact CinemaFluidFrame for the 8 nearest active cars around `focus_pos`.
    // Consumes pending physics dt (0 when paused or on an intermediate 120Hz display frame).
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
