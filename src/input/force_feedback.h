#pragma once

// Native controller feedback beyond DS2 rumble: DualSense adaptive triggers,
// Xbox impulse triggers and wheel force feedback (SDL haptics).
//
// The race feeds a ForceFeedbackState every frame through
// InputManager::set_force_feedback(); InputManager routes it to the player's
// device. Effects stop by themselves when no state arrives for a moment
// (pause, menus, screen change). Configuration, [ffb] in config.ini:
//
//   enabled  = on      ; master switch
//   triggers = on      ; DualSense brake resistance and throttle buzz / Xbox impulse triggers
//   wheel    = on      ; wheel force feedback (spring + steering force)
//   strength = 1.0     ; overall wheel force (0..2)
//   spring   = 0.6     ; self-centring spring at speed (0..1)
//   trigger_force = 0.6 ; DualSense brake resistance, Xbox brake trigger's ABS throb (0..1, 0: none)
//   throttle_buzz = 0.5 ; the throttle trigger's buzz at the edge of grip, DualSense and Xbox (0..1, 0: none)
//   invert   = off     ; flip the wheel's steering force direction

#include "base/bytes.h"

#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_haptic.h>
#include <SDL3/SDL_joystick.h>

#include <array>
#include <string>
#include <vector>

namespace gt3r {

class IniDocument;

struct ForceFeedbackState {
    float speed_kmh = 0;    // vehicle speed
    float brake = 0;        // brake pedal as applied, 0..1
    float abs_level = 0;    // 0..1 the ABS at work, or a wheel locking without it (VehicleTelemetry::abs_level)
    float steer_force = 0;  // -1..1 force the wheel should apply; positive turns it clockwise (right)
    float jolt = 0;         // 0..1 impact this frame (walls, cars)
    float traction = 0;     // 0..1 the driven wheels at the edge of their grip under throttle (VehicleTelemetry::traction_level)
    float understeer = 0;   // GT3's steering indicators: 0..1 the yaw rate short of what the steering asks
    float oversteer = 0;    // 0..1 the rear tyres past their slip threshold
    bool triggers_on = true; // the Vibration option: the triggers
    bool wheel_on = true;    // the GT FORCE Force Feedback option: the wheel
};

struct ForceFeedbackConfig {
    bool enabled = true, triggers = true, wheel = true, invert = false;
    float strength = 1.0f, spring = 0.6f, trigger_force = 0.6f;
    float throttle_buzz = 0.5f; // the DualSense throttle trigger's buzz at full traction level, 0..1
    float steering = 1.0f;   // the steering force's share of `strength`, 0..1 (0: the spring alone)
    float understeer = 0.5f; // Modern: how much of the wheel's force goes at full understeer, 0..1
    std::string wheel_mode = "auto"; // auto (modern) | modern | gt3

    bool gt3_wheel() const { return wheel_mode == "gt3"; }

    static ForceFeedbackConfig load(const IniDocument& ini);
    void save(IniDocument& ini) const;
};

namespace ffb {

// DualSense trigger effect blocks (11 bytes, SDL's DS5 effects packet layout).
using TriggerEffect = std::array<u8, 11>;
TriggerEffect trigger_off();
// Constant resistance from `start` (0..1 of the travel) with force 0..1.
TriggerEffect trigger_resistance(float start, float force);
// Vibration at `hz` with amplitude 0..1, from `start`.
TriggerEffect trigger_vibration(float start, int hz, float amplitude);
// What the brake and throttle triggers should do for a state (pure; unit-tested). The throttle's takes
// `s.traction` as felt_traction gives it: in steps of kThrottleStep, each a new packet.
TriggerEffect brake_trigger_effect(const ForceFeedbackState& s, const ForceFeedbackConfig& c);
TriggerEffect throttle_trigger_effect(const ForceFeedbackState& s, const ForceFeedbackConfig& c);
// The throttle trigger's buzz: its frequency, and the traction level as the finger feels it. The raw level
// flickers between 0 and a little tick to tick while a driven tire sits at its best; every start of the
// buzz is a kick that moves the trigger, which moves the throttle, which moves the slip. Felt, it rises in
// kThrottleRiseSeconds and falls in kThrottleFallSeconds, starts at kThrottleStep, and once started stays
// on until the raw level has been 0 for kThrottleHoldSeconds.
constexpr int kThrottleHz = 60; // a higher buzz moves the trigger less for the same strength
constexpr float kThrottleStep = 0.125f, kThrottleRiseSeconds = 0.1f, kThrottleFallSeconds = 0.25f,
                kThrottleHoldSeconds = 0.3f;
struct ThrottleFeel {
    float level = 0; // 0, or kThrottleStep .. 1
    float hold = 0;  // seconds left on at kThrottleStep or more
};
ThrottleFeel felt_traction(ThrottleFeel f, float traction, float dt);
// The DualSense effects packet for both triggers (SDL_SendGamepadEffect's payload) with the motors SDL
// plays in it, 0..255 each (0, 0: none), the way SDL's own packets carry them: `improved` for the
// rumble emulation of firmware 2.24 and newer, else the older one at half strength.
using Ds5Packet = std::array<u8, 47>;
Ds5Packet ds5_trigger_packet(const TriggerEffect& left, const TriggerEffect& right, u8 low, u8 high, bool improved);

// Wheel: spring coefficient and constant-force level, both 0..32767 / +-32767. GT3 original sends GT3's
// force alone, over a spring that doesn't change with speed; Modern firms the spring up with speed, adds
// a kick on impacts and lightens the wheel in understeer, and fades the spring in a slide.
int wheel_spring_coefficient(const ForceFeedbackState& s, const ForceFeedbackConfig& c);
int wheel_constant_level(const ForceFeedbackState& s, const ForceFeedbackConfig& c);
// GT3's steering indicators as the wheel plays them, a step of `dt` seconds on from `felt`: they jump
// tick to tick (0 to 0.65 and back at a turn-in, where the yaw rate lags the steering).
float eased_indicator(float felt, float indicator, float dt);
// Whether the wheel's effects, started at `started` seconds, play them again at `now`. SDL's DirectInput
// (Windows) and macOS backends turn an infinite length into 4294966296 microseconds, not the API's
// INFINITE; each wheel's driver then fits that into its own duration field, where it can come out
// ~30 s (issue 276). Our SDL patch makes the length infinite (playing the effects again alone still left a
// wheel without force after ~30 s, issue 444); this stays for an SDL without the patch. Linux and SDL's Logitech driver play it as
// infinite: never due there.
constexpr double kWheelRerunSeconds = 5.0;
bool wheel_rerun_due(double started, double now);

// Xbox impulse trigger strengths 0..1, from a level the motors can play: the brake's at time `t` seconds (the ABS
// level, throbbing at 10 Hz), the throttle's (the traction level). Scaled by trigger_force and throttle_buzz over their
// defaults, so the default settings play the levels as they are.
float impulse_brake(const ForceFeedbackState& s, const ForceFeedbackConfig& c, double t);
float impulse_throttle(const ForceFeedbackState& s, const ForceFeedbackConfig& c);

} // namespace ffb

// Device side: owns haptic handles and avoids resending unchanged effects.
class ForceFeedback {
public:
    ~ForceFeedback();
    void configure(const ForceFeedbackConfig& c) { cfg_ = c; }
    const ForceFeedbackConfig& config() const { return cfg_; }

    // `brake_trigger`, `throttle_trigger`: SDL_GAMEPAD_AXIS_LEFT/RIGHT_TRIGGER bound to the brake
    // and the throttle, or -1. `joystick` is used for haptics when `gamepad` is null (wheels).
    void apply(SDL_JoystickID id, SDL_Gamepad* gamepad, SDL_Joystick* joystick, int brake_trigger,
               int throttle_trigger, const ForceFeedbackState& s, double time);
    void stop(SDL_JoystickID id);
    void forget(SDL_JoystickID id); // device removed (handles closed by SDL)
    // The motors SDL plays on a gamepad from now on (InputManager::set_rumble, 0..255 each): the
    // DualSense's trigger packets carry them.
    void rumbling(SDL_JoystickID id, u8 low, u8 high);
    // Whether the wheel's force effects are ours (a spring or constant force made). Joystick rumble
    // must not reach it then: SDL's DirectInput and macOS rumble resets the device's force
    // feedback the first time it runs, which removes those effects.
    bool drives_wheel(SDL_JoystickID id) const;
    // Whether a joystick plays a wheel's forces, a spring and a constant force. A rumble motor
    // doesn't, whatever a driver says of force feedback: this tells a wheel from a pad SDL has no
    // mapping for (is_wheel). Opens the haptic device and closes it again.
    static bool has_wheel_forces(SDL_Joystick* joystick);

private:
    struct Dev {
        SDL_JoystickID id = 0;
        SDL_Gamepad* gamepad = nullptr;
        bool active = false;
        bool sent_triggers = false;  // a DS5 trigger packet is in effect
        ffb::TriggerEffect sent_left{}, sent_right{}; // its trigger blocks
        u8 rumble_low = 0, rumble_high = 0; // the motors SDL plays (rumbling), since rumble_ticks
        Uint64 rumble_ticks = 0;            // SDL_GetTicks()
        bool impulse_on = false;
        SDL_Haptic* haptic = nullptr;
        bool haptic_tried = false;
        float understeer = 0, oversteer = 0; // ffb::eased_indicator
        ffb::ThrottleFeel throttle;          // ffb::felt_traction, at throttle_at
        double throttle_at = 0;
        double eased_at = 0;                 // their time
        double effects_at = 0;               // when the wheel's effects last (re)started (ffb::wheel_rerun_due)
        bool effects_failed = false;         // a refused effect call is logged (check_effect)
        int spring_id = -1, constant_id = -1;
        int spring_coef = -1, constant_level = 0x7fffffff;
    };
    Dev& dev(SDL_JoystickID id);
    void stop(Dev& d);
    void send_triggers(Dev& d, const ffb::TriggerEffect& left, const ffb::TriggerEffect& right);
    static void check_effect(Dev& d, bool ok, const char* what);
    void apply_wheel(Dev& d, SDL_Joystick* joystick, const ForceFeedbackState& s, double time, bool restart = false);

    ForceFeedbackConfig cfg_;
    std::vector<Dev> devs_;
};

} // namespace gt3r
