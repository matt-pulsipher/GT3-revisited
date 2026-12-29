#pragma once

// VR headsets through OpenXR (Meta Quest, PC VR; docs/dev/VR.md). Without GT3R_XR none of this is
// compiled.
//
// The game keeps drawing with its 2D renderer, into a canvas (a render target) instead of a
// window: menus, movies and replays show on a large virtual screen in front of the player.
// While driving, the race screen draws a stereo frame instead: each eye's view of the course
// from the head pose the headset reports, into that eye's canvas, and the HUD into the canvas,
// which then floats in front of the car as a transparent panel.
//
// Per frame (App::iterate):
//   begin_frame()           waits for the headset's next frame and locates the eyes
//   ... update, then draw into canvas() and, for a stereo frame, eye(i).canvas ...
//   SDL_RenderPresent()     submits the 2D renderer's work
//   end_frame()             copies the canvases into the headset's swapchains and submits
//                           the layers (the screen, or the eyes plus the HUD panel); a
//                           desktop's window shows the same picture (mirror_to)

#if GT3R_XR

#include "base/bytes.h"
#include "render/math3d.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace gt3r {
class IniDocument;
}

namespace gt3r::xr {

// A rigid transform: position (metres) and a unit quaternion.
struct Pose {
    render::Vec3 pos;
    float qw = 1, qx = 0, qy = 0, qz = 0;
    render::Mat4 matrix() const { return render::translate(pos) * render::rotate_quat(qw, qx, qy, qz); }
};

// One eye of the current frame.
struct Eye {
    Pose pose; // in the seated space: origin at the player's head when centred, -z ahead, y up
    // Field of view as the tangents of the half angles (left and down negative).
    float tan_left = -1, tan_right = 1, tan_down = -1, tan_up = 1;
    int width = 0, height = 0;     // canvas size in pixels
    SDL_Texture* canvas = nullptr; // render target of the 2D renderer, copied to the headset
    render::Mat4 projection(float znear, float zfar) const {
        return render::frustum(tan_left, tan_right, tan_down, tan_up, znear, zfar);
    }
};

// A w x h picture centred on a tw x th target: whole inside it, or (`cover`) filling it, cropped.
inline SDL_FRect fit_picture(int w, int h, float tw, float th, bool cover) {
    const float a = tw / float(w), b = th / float(h), k = cover ? std::max(a, b) : std::min(a, b);
    return {(tw - float(w) * k) / 2, (th - float(h) * k) / 2, float(w) * k, float(h) * k};
}

// The eye's picture on a tw x th target so that the target is filled by the widest view about
// the head's forward direction that the picture holds, with that direction at the target's
// center ([vr] window_crop). An eye's lens is off center (it sees further to its own side than
// toward the nose), so the picture's own middle looks toward that side. The eye's pose and the
// head's are of the same frame; when the head's direction is not in the picture, the picture's
// middle at the target's center (fit_picture, cover).
SDL_FRect fit_eye_centered(const Eye& eye, const Pose& head, float tw, float th);

// [vr] seat_side: where the player sits across the car in the in-car views. Car: the seat the car
// driven has its own driver in (race::find_driver_seat, data::CarDatabase::driver_side).
enum class SeatSide : u8 { Center, Left, Right, Car };

// [vr] in config.ini (Settings > VR).
struct Settings {
    bool stereo = true;          // stereo = on: races in 3D; off: on the virtual screen
    bool level_horizon = false;  // level_horizon = on: the in-car view ignores the car's pitch and roll
    float body_roll = 1;         // body_roll = 0..100: the share of the car's roll the in-car views roll with (0 level)
    bool show_car = false;       // car_body = on: the own car's body around the in-car view
    bool clear_windows = true;   // car_windows = clear: that body (and an in-car custom camera's) without its tinted glass
    bool wheel = false;          // steering = wheel: both grips held, turn the controllers like a wheel
    int wheel_degrees = 180;     // wheel_degrees: rotation from full left to full right
    float screen_distance = 2.4f, screen_width = 2.6f; // menus' virtual screen (metres)
    float hud_distance = 1.3f, hud_width = 1.5f;       // the race HUD panel in front of the car
    float hud_drop = 0.12f;                            // HUD panel centre below eye level
    float seat_forward = 0, seat_height = 0;           // in-car views, in-car custom cameras: from the car's camera (metres)
    SeatSide seat_side = SeatSide::Center;             // seat_side = center | left | right | car: in-car views
    float seat_offset = 0.36f;                         // seat_offset: a side seat's distance from the centre line (metres)
    // The seat from the car's camera in the car's frame (x right, y up, z back), in the in-car
    // views. `car_side`: the seat the driven car has its driver in, for seat_side = car: -1 left,
    // 1 right, 0 when nothing says (the middle).
    render::Vec3 seat(int car_side) const {
        const int side = seat_side == SeatSide::Left ? -1 : seat_side == SeatSide::Right ? 1 : seat_side == SeatSide::Car ? car_side : 0;
        return {float(side) * seat_offset, seat_height, -seat_forward};
    }
    int refresh_hz = 90;      // refresh = 60 .. 144 Hz: the nearest rate the headset offers is requested
    float eye_scale = 1.0f;   // resolution = 0.5 .. 1.5 of the headset's recommended size
    bool window_crop = true;  // window_crop = on: the desktop window's eye view centered where the head looks
    static Settings load(const IniDocument& cfg);
    void save(IniDocument& cfg) const;
};

class Session {
public:
    // Properties for SDL_CreateGPUDeviceWithProperties that create the device through the
    // headset's OpenXR runtime (instance and system written back on success), with the
    // optional extensions the runtime supports. False when no OpenXR loader or runtime exists,
    // or (desktops) no runtime has a headset: `runtime`, the [vr] runtime setting, says which
    // ones are looked at (xr_runtimes.cpp).
    struct DeviceRequest {
        std::string runtime; // auto: the system's OpenXR runtime, then a running SteamVR; steamvr; meta
        u64 instance = 0, system = 0;
        std::vector<std::string> extensions;
        std::vector<const char*> names;
    };
    static bool prepare_device(SDL_PropertiesID props, DeviceRequest& req);
    // After SDL_CreateGPUDeviceWithProperties failed with prepare_device's properties: whether to
    // wait a second and try again (desktops, for a while: the runtime has a headset, but its
    // compositor may still be starting, as SteamVR's is just after it starts).
    static bool retry_device(int attempt);
    // The [vr] runtime choices besides auto that this computer has, as (setting, name): Windows,
    // SteamVR and Meta's when installed; elsewhere none.
    static std::vector<std::pair<std::string, std::string>> runtime_choices();

    // The session for a device created with prepare_device's properties. `renderer` is the
    // device's offscreen 2D renderer (canvases are its render targets).
    static std::unique_ptr<Session> create(SDL_GPUDevice* device, SDL_Renderer* renderer, const DeviceRequest& req,
                                           const Settings& settings);
    ~Session();
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;

    // Events: session state changes, the runtime asking the app to quit, lost focus.
    void poll();
    bool running() const;       // frames are being produced (the session has begun)
    bool focused() const;       // input reaches the app (not the system menu)
    bool exit_requested() const;
    // True once after the session lost focus (the system menu opened): races pause.
    bool take_focus_lost();

    // Waits for the next display frame and locates the eyes. False when no frame should be
    // made now (session not running): sleep briefly and skip rendering.
    bool begin_frame();
    // After SDL_RenderPresent: hands this frame's canvases to the compositor.
    void end_frame();
    // Desktops: `window` shows what the headset shows from now on: the screen, or the left eye
    // cropped to the window under the HUD. Never paces the headset's frames. False: it stays empty.
    bool mirror_to(SDL_Window* window);
    // Seconds between the headset's frames (the display refresh).
    double frame_interval() const;
    // Predicted display time of the current frame (XrTime, nanoseconds).
    s64 display_time() const;

    // The 2D canvas: the game's 640x360 UI space at 2x (render target of the 2D renderer).
    SDL_Texture* canvas() const { return canvas_; }
    int canvas_width() const { return canvas_w_; }
    int canvas_height() const { return canvas_h_; }

    // A stereo frame this frame: eyes drawn into eye(i).canvas, the canvas holds the HUD over a
    // transparent background. Call before end_frame(); otherwise the canvas is the screen.
    void submit_stereo() { stereo_ = true; }
    bool stereo_submitted() const { return stereo_; }
    bool eyes_valid() const { return eyes_valid_; } // the eye poses of this frame are tracked
    const Eye& eye(int i) const { return eyes_[i]; }
    // The head (between the eyes) in the seated space, this frame.
    Pose head() const;

    // Re-centres the seated space on the head (its position and heading) at the next frame.
    void recenter() { recenter_pending_ = true; }

    const Settings& settings() const { return settings_; }
    void set_settings(const Settings& s);
    // Display refresh rates the headset offers (empty: fixed rate).
    const std::vector<float>& refresh_rates() const;
    // The OpenXR runtime in use, with its version ("SteamVR/OpenXR 2.15.4").
    const std::string& runtime_name() const { return runtime_name_; }

    // Controllers (xr_input.cpp): reads the actions into the virtual gamepad. With
    // `pointer_allowed` (menus, not driving) the right controller also points at the virtual
    // screen: while it does, its trigger clicks there instead of acting as the pad's trigger.
    void update_input(double dt, bool pointer_allowed);
    void rumble(float low, float high, Uint32 ms);
    // Where the pointer hits the screen this frame, (u, v) in 0..1 from the top left.
    bool pointer(float& u, float& v, bool& pressed) const;
    // The pointer is over something the page takes clicks on (App::xr_pointer, each frame): A
    // pressed there clicks as the trigger does instead of being the pad's A.
    void set_a_clicks(bool on) { a_clicks_ = on; }

    struct Impl;

private:
    Session() = default;
    std::unique_ptr<Impl> impl_;
    Settings settings_;
    std::string runtime_name_;
    SDL_Texture* canvas_ = nullptr;
    int canvas_w_ = 1280, canvas_h_ = 720;
    Eye eyes_[2];
    bool eyes_valid_ = false;
    bool stereo_ = false;
    bool hud_panel_ = false; // the last frame showed the canvas as the race's HUD panel (not the screen)
    bool pointer_on_ = false, pointer_pressed_ = false;
    float pointer_u_ = 0, pointer_v_ = 0;
    bool pull_ = false, pull_free_ = false; // the trigger pulled; the ray left where the pull began
    float pull_u_ = 0, pull_v_ = 0;
    bool trigger_down_ = false;
    bool a_clicks_ = false, a_held_ = false, a_click_ = false; // a_click_: this A press clicks
    bool recenter_pending_ = false;
};

} // namespace gt3r::xr

#endif // GT3R_XR
