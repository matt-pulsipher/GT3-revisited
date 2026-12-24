// Controller feedback shaping (input/force_feedback.h). Device output itself
// needs hardware; these check the effect values the devices are sent.

#include "test_framework.h"

#include "base/config.h"
#include "input/force_feedback.h"
#include "input/input_manager.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

using namespace gt3r;

TEST(ffb_dualsense_brake_trigger) {
    ForceFeedbackConfig c;
    ForceFeedbackState s;
    s.speed_kmh = 100;
    ffb::TriggerEffect e = ffb::brake_trigger_effect(s, c);
    CHECK(e[0] == 0x01);                 // continuous resistance
    CHECK(e[2] == u8(std::lround(0.6f * 255))); // trigger_force at speed
    s.speed_kmh = 0;
    CHECK(ffb::brake_trigger_effect(s, c)[2] < e[2]); // lighter when stopped
    s.abs_level = 1;
    ffb::TriggerEffect abs = ffb::brake_trigger_effect(s, c);
    CHECK(abs[0] == 0x06 && abs[1] > 0 && abs[2] == 63); // vibration while ABS works, by its level from zero
    s.abs_level = 0.25f;
    CHECK(ffb::brake_trigger_effect(s, c)[2] == 16);
    c.triggers = false;
    CHECK(ffb::brake_trigger_effect(s, c) == ffb::trigger_off());
    c.triggers = true;
    c.enabled = false;
    CHECK(ffb::brake_trigger_effect(s, c)[0] == 0x05);
}

TEST(ffb_dualsense_throttle_trigger) {
    ForceFeedbackConfig c;
    ForceFeedbackState s;
    CHECK(ffb::throttle_trigger_effect(s, c) == ffb::trigger_off()); // grip to spare: free
    s.traction = ffb::kThrottleStep;
    ffb::TriggerEffect light = ffb::throttle_trigger_effect(s, c);
    CHECK(light[0] == 0x06 && light[1] == ffb::kThrottleHz && light[2] == 4); // a buzz nearing the edge of grip
    s.traction = 0.15f;
    CHECK(ffb::throttle_trigger_effect(s, c) == light); // in steps: no new packet for a small change
    s.traction = 1;
    CHECK(ffb::throttle_trigger_effect(s, c)[2] == 32); // stronger past it, to throttle_buzz
    c.throttle_buzz = 1;
    CHECK(ffb::throttle_trigger_effect(s, c)[2] == 63);
    c.throttle_buzz = 0;
    CHECK(ffb::throttle_trigger_effect(s, c) == ffb::trigger_off());
    c.throttle_buzz = 0.5f;
    c.triggers = false;
    CHECK(ffb::throttle_trigger_effect(s, c) == ffb::trigger_off());
    c.triggers = true;
    c.enabled = false;
    CHECK(ffb::throttle_trigger_effect(s, c) == ffb::trigger_off());
}

// A traction level flickering between 0 and a little each tick (a driven tire at its best) starts the buzz once and
// holds it, rather than starting it again at every tick.
TEST(ffb_throttle_buzz_holds_through_flicker) {
    const float dt = 1.0f / 60;
    ffb::ThrottleFeel f;
    int starts = 0;
    bool on = false;
    for (int i = 0; i < 120; ++i) {
        f = ffb::felt_traction(f, i % 2 ? 0.05f : 0.0f, dt);
        starts += f.level > 0 && !on;
        on = f.level > 0;
    }
    CHECK(starts == 1 && on && f.level >= ffb::kThrottleStep);
    // Off once the level has stayed 0 past the hold.
    int ticks = 0;
    while (f.level > 0 && ticks < 120) f = ffb::felt_traction(f, 0, dt), ++ticks;
    CHECK(f.level == 0 && ticks >= int(ffb::kThrottleHoldSeconds / dt) && ticks < 40);
    // A real slide rises to its level within a tenth of a second or so.
    for (int i = 0; i < 12; ++i) f = ffb::felt_traction(f, 1, dt);
    CHECK(f.level > 0.85f);
}

// The trigger packet keeps the motors SDL plays, as SDL's own packets do (bytes as SDL_hidapi_ps5.c's
// DS5EffectsState_t): without the rumble bits the pad drops back to its audio haptics and the rumble stops.
TEST(ffb_dualsense_packet_keeps_rumble) {
    const ffb::TriggerEffect brake = ffb::trigger_resistance(0.2f, 0.6f), off = ffb::trigger_off();
    ffb::Ds5Packet p = ffb::ds5_trigger_packet(brake, off, 0, 0, true);
    CHECK(p[0] == (0x04 | 0x08) && p[2] == 0 && p[3] == 0 && p[38] == 0); // no rumble: triggers only
    CHECK(std::equal(brake.begin(), brake.end(), p.begin() + 21)); // left trigger block
    CHECK(std::equal(off.begin(), off.end(), p.begin() + 10));     // right trigger block
    // Firmware 2.24 on: the improved rumble emulation at full strength.
    p = ffb::ds5_trigger_packet(brake, off, 200, 100, true);
    CHECK(p[0] == (0x04 | 0x08 | 0x02) && p[38] == 0x04);
    CHECK(p[3] == 200 && p[2] == 100); // left (low-frequency) motor, right (high-frequency) motor
    // Older firmware: the rumble emulation, halved as SDL halves it.
    p = ffb::ds5_trigger_packet(brake, off, 200, 0, false);
    CHECK(p[0] == (0x04 | 0x08 | 0x02 | 0x01) && p[38] == 0);
    CHECK(p[3] == 100 && p[2] == 0);
}

TEST(ffb_xbox_impulse_throbs_only_with_abs) {
    ForceFeedbackState s;
    const ForceFeedbackConfig c;
    CHECK(ffb::impulse_brake(s, c, 0.01) == 0.0f && ffb::impulse_throttle(s, c) == 0.0f);
    s.abs_level = 1;
    int high = 0;
    float peak = 0, low = 1;
    for (int i = 0; i < 100; ++i) {
        const float v = ffb::impulse_brake(s, c, i / 100.0);
        high += v > 0.5f ? 1 : 0;
        peak = std::max(peak, v), low = std::min(low, v);
    }
    CHECK(high > 40 && high < 60 && std::fabs(peak - 1.0f) < 1e-6f); // half the time at the level
    CHECK(std::fabs(low - 0.4f) < 1e-6f);                            // the motor never stops
    s.abs_level = 0.05f;
    peak = 0;
    for (int i = 0; i < 100; ++i) peak = std::max(peak, ffb::impulse_brake(s, c, i / 100.0));
    CHECK(peak > 0.3f && peak < 0.4f); // a faint ABS still turns the motor
    s.traction = 0.05f;
    const float faint = ffb::impulse_throttle(s, c);
    CHECK(faint > 0.3f && faint < 0.4f);
    s.traction = 1;
    CHECK(std::fabs(ffb::impulse_throttle(s, c) - 1.0f) < 1e-6f);
}

TEST(ffb_xbox_impulse_follows_trigger_settings) {
    ForceFeedbackConfig c;
    ForceFeedbackState s;
    s.abs_level = s.traction = 1;
    c.trigger_force = 0.3f, c.throttle_buzz = 0.25f; // half the defaults
    CHECK(std::fabs(ffb::impulse_brake(s, c, 0) - 0.5f) < 1e-6f);
    CHECK(std::fabs(ffb::impulse_throttle(s, c) - 0.5f) < 1e-6f);
    c.trigger_force = c.throttle_buzz = 1; // never past full
    CHECK(ffb::impulse_brake(s, c, 0) == 1.0f && ffb::impulse_throttle(s, c) == 1.0f);
    s.abs_level = s.traction = 0.05f; // a faint level grows above the default
    CHECK(ffb::impulse_brake(s, c, 0) > 0.5f && ffb::impulse_throttle(s, c) > 0.6f);
    c.trigger_force = c.throttle_buzz = 0;
    CHECK(ffb::impulse_brake(s, c, 0) == 0.0f && ffb::impulse_throttle(s, c) == 0.0f);
}

TEST(ffb_wheel_spring_and_force) {
    ForceFeedbackConfig c;
    ForceFeedbackState s;
    int stopped = ffb::wheel_spring_coefficient(s, c);
    s.speed_kmh = 200;
    int fast = ffb::wheel_spring_coefficient(s, c);
    CHECK(stopped > 0 && fast > stopped * 4);
    CHECK(fast <= 32767);
    s.steer_force = 0.5f;
    CHECK(std::abs(ffb::wheel_constant_level(s, c) - 16384) <= 1);
    c.invert = true;
    CHECK(ffb::wheel_constant_level(s, c) < 0);
    c.invert = false;
    s.steer_force = 3.0f;
    CHECK(ffb::wheel_constant_level(s, c) == 32767);
    c.wheel = false;
    CHECK(ffb::wheel_constant_level(s, c) == 0 && ffb::wheel_spring_coefficient(s, c) == 0);
}

// GT3 original is GT3's force alone over a plain spring: nothing on impacts, in understeer or in a slide.
TEST(ffb_wheel_gt3_original) {
    ForceFeedbackConfig c;
    CHECK(!c.gt3_wheel());
    c.wheel_mode = "gt3";
    CHECK(c.gt3_wheel());
    ForceFeedbackState s;
    const int stopped = ffb::wheel_spring_coefficient(s, c);
    CHECK(stopped == int(std::lround(c.spring * 32767.0f)));
    s.speed_kmh = 200, s.understeer = 1, s.oversteer = 1;
    CHECK(ffb::wheel_spring_coefficient(s, c) == stopped); // no change with speed or grip
    s.steer_force = 0.5f, s.jolt = 1;
    CHECK(std::abs(ffb::wheel_constant_level(s, c) - 16384) <= 1);
}

// Modern's understeer: the force and the spring go by the setting's share at full understeer, the
// spring also out of a slide; a setting of 0 changes nothing. Bumps and hits stay.
TEST(ffb_wheel_modern_understeer) {
    ForceFeedbackConfig c;
    ForceFeedbackState s;
    s.speed_kmh = 200, s.steer_force = 0.8f;
    const int grip = ffb::wheel_constant_level(s, c), spring = ffb::wheel_spring_coefficient(s, c);
    s.understeer = 1;
    CHECK(std::abs(ffb::wheel_constant_level(s, c) - grip / 2) <= 1);
    CHECK(std::abs(ffb::wheel_spring_coefficient(s, c) - spring / 2) <= 1);
    s.steer_force = -0.8f;
    CHECK(std::abs(ffb::wheel_constant_level(s, c) + grip / 2) <= 1); // the same either way
    s.steer_force = 0.8f;
    c.understeer = 0;
    CHECK(ffb::wheel_constant_level(s, c) == grip && ffb::wheel_spring_coefficient(s, c) == spring);
    c.understeer = 0.5f;
    s.understeer = 0, s.oversteer = 1;
    CHECK(ffb::wheel_constant_level(s, c) == grip); // the slide's force is GT3's
    CHECK(ffb::wheel_spring_coefficient(s, c) == 0);
    s.oversteer = 0, s.steer_force = 0, s.jolt = 1;
    CHECK(ffb::wheel_constant_level(s, c) == 16384);
}

// The steering force and the spring each go to 0 without the other, for the spring or the force alone.
TEST(ffb_wheel_force_and_spring_apart) {
    ForceFeedbackConfig c;
    ForceFeedbackState s;
    s.speed_kmh = 200, s.steer_force = 0.5f;
    const int level = ffb::wheel_constant_level(s, c), spring = ffb::wheel_spring_coefficient(s, c);
    c.steering = 0;
    CHECK(ffb::wheel_constant_level(s, c) == 0 && ffb::wheel_spring_coefficient(s, c) == spring);
    s.jolt = 1;
    CHECK(ffb::wheel_constant_level(s, c) == 0); // no kick either
    s.jolt = 0;
    c.steering = 1, c.spring = 0;
    CHECK(ffb::wheel_constant_level(s, c) == level && ffb::wheel_spring_coefficient(s, c) == 0);
    c.spring = 0.6f, c.strength = 0.5f;
    CHECK(std::abs(ffb::wheel_constant_level(s, c) - level / 2) <= 1);
    CHECK(std::abs(ffb::wheel_spring_coefficient(s, c) - spring / 2) <= 1);
}

// As GT3, the GT FORCE option switches the wheel's force and Vibration doesn't; Vibration the triggers.
TEST(ffb_options_switch_wheel_and_triggers_apart) {
    ForceFeedbackConfig c;
    ForceFeedbackState s;
    s.speed_kmh = 100, s.steer_force = 0.5f, s.abs_level = 1, s.traction = 1;
    s.triggers_on = false;
    CHECK(ffb::wheel_constant_level(s, c) != 0 && ffb::wheel_spring_coefficient(s, c) != 0);
    CHECK(ffb::brake_trigger_effect(s, c) == ffb::trigger_off() && ffb::throttle_trigger_effect(s, c) == ffb::trigger_off());
    CHECK(ffb::impulse_brake(s, c, 0) == 0 && ffb::impulse_throttle(s, c) == 0);
    s.triggers_on = true, s.wheel_on = false;
    CHECK(ffb::wheel_constant_level(s, c) == 0 && ffb::wheel_spring_coefficient(s, c) == 0);
    CHECK(ffb::brake_trigger_effect(s, c) != ffb::trigger_off() && ffb::impulse_throttle(s, c) > 0);
}

TEST(ffb_indicators_eased) {
    CHECK(ffb::eased_indicator(0, 0.65f, 0) == 0);
    float felt = ffb::eased_indicator(0, 1, 1.0f / 60);
    CHECK(felt > 0.06f && felt < 0.07f);                       // a one-tick spike barely moves it
    CHECK(ffb::eased_indicator(felt, 0, 1.0f / 60) < felt);
    CHECK(ffb::eased_indicator(0, 1, 1) == 1 && ffb::eased_indicator(0, 3, 1) == 1); // long gaps land, in range
    for (int i = 0; i < 120; ++i) felt = ffb::eased_indicator(felt, 0.5f, 1.0f / 60);
    CHECK(std::fabs(felt - 0.5f) < 0.01f);
}

TEST(ffb_wheel_rerun_before_driver_length_ends) {
    // Issue 276: on Windows and macOS an "infinite" wheel effect ends after ~30 s on some wheels.
#if defined(_WIN32) || defined(__APPLE__)
    CHECK(!ffb::wheel_rerun_due(10.0, 10.0 + ffb::kWheelRerunSeconds - 0.01));
    CHECK(ffb::wheel_rerun_due(10.0, 10.0 + ffb::kWheelRerunSeconds));
    CHECK(ffb::kWheelRerunSeconds < 30.0);
#else
    CHECK(!ffb::wheel_rerun_due(0.0, 3600.0)); // infinite on Linux and SDL's Logitech driver
#endif
}

TEST(ffb_config_roundtrip) {
    IniDocument ini = IniDocument::parse("[ffb]\nenabled = off\nwheel = off\nstrength = 5\nspring = 0.3\ninvert = on\n"
                                         "wheel_mode = GT3\nsteering = 0.25\nundersteer = 7\nthrottle_buzz = 0.2\n");
    ForceFeedbackConfig c = ForceFeedbackConfig::load(ini);
    CHECK(!c.enabled && !c.wheel && c.triggers && c.invert);
    CHECK(c.strength == 2.0f && c.understeer == 1.0f); // clamped
    IniDocument out;
    c.save(out);
    ForceFeedbackConfig d = ForceFeedbackConfig::load(out);
    CHECK(!d.enabled && !d.wheel && d.invert && std::fabs(d.spring - 0.3f) < 1e-3f);
    CHECK(d.gt3_wheel() && std::fabs(d.steering - 0.25f) < 1e-3f && d.understeer == 1.0f);
    CHECK(std::fabs(d.throttle_buzz - 0.2f) < 1e-3f);
    CHECK(ForceFeedbackConfig::load(IniDocument::parse("[ffb]\nwheel_mode = sideways\n")).wheel_mode == "auto");
    CHECK(ForceFeedbackConfig::load(IniDocument::parse("[ffb]\nwheel_mode = modern\n")).wheel_mode == "modern");
}

TEST(ffb_nonfinite_trigger_settings_use_defaults) {
    const ForceFeedbackConfig defaults;
    for (const char* value : {"nan", "inf", "-inf"}) {
        IniDocument ini;
        ini.set("ffb", "trigger_force", value);
        ini.set("ffb", "throttle_buzz", value);
        const auto c = ForceFeedbackConfig::load(ini);
        CHECK(c.trigger_force == defaults.trigger_force);
        CHECK(c.throttle_buzz == defaults.throttle_buzz);
    }
}

TEST(ffb_input_manager_without_devices) {
    InputManager input; // no devices: must be a harmless no-op
    ForceFeedbackState s;
    s.abs_level = 1;
    input.set_force_feedback(0, s);
    input.update(0.016);
    input.update(0.5); // times out
    CHECK(input.ffb_config().enabled);
    input.set_rumble(0, PadRumble{160, 200}); // no device: nothing to rumble
    ForceFeedback ffb;
    CHECK(!ffb.drives_wheel(1)); // no wheel effects made: joystick rumble still goes to the device
}

TEST(phone_vibration_only_without_controller_rumble) {
    // Off by default; on, only player 1 and only when the device driving them has no rumble motor.
    CHECK(!use_phone_vibrator(false, 0, false));
    CHECK(use_phone_vibrator(true, 0, false));  // built-in controls / touch / a pad without motors
    CHECK(!use_phone_vibrator(true, 0, true));  // a controller that rumbles itself
    CHECK(!use_phone_vibrator(true, 1, false)); // player 2 never shakes the phone
    CHECK(phone_vibration_strength(PadRumble{}) == 0);
    CHECK(std::fabs(phone_vibration_strength(PadRumble{0, 255}) - 1.0f) < 1e-6f);
    CHECK(std::fabs(phone_vibration_strength(PadRumble{153, 0}) - 0.6f) < 1e-6f);
    CHECK(std::fabs(phone_vibration_strength(PadRumble{160, 200}) - 200 / 255.0f) < 1e-6f);
}

TEST(dualsense_rumble_right_grip) {
    // A DualSense gets the small motor (the right grip) 1.75 times stronger, at most full; the large motor as sent.
    const PadRumble a = dualsense_rumble(PadRumble{100, 120});
    CHECK(a.small == 175 && a.large == 120);
    const PadRumble b = dualsense_rumble(PadRumble{200, 0});
    CHECK(b.small == 255 && b.large == 0);
    const PadRumble c = dualsense_rumble(PadRumble{});
    CHECK(c.small == 0 && c.large == 0);
    InputManager input;
    CHECK(!input.phone_vibration());
    input.load(IniDocument::parse("[player1]\nphone_vibration = on\n"));
    CHECK(input.phone_vibration());
    input.set_rumble(0, PadRumble{160, 200}); // no vibrator off Android: a harmless no-op
    input.set_rumble(0, PadRumble{});
    IniDocument out;
    input.save(out);
    CHECK(out.get("player1", "phone_vibration") == "on" && !out.get("player2", "phone_vibration"));
    InputManager fresh;
    IniDocument def;
    fresh.save(def);
    CHECK(def.get("player1", "phone_vibration") == "off");
}

TEST(race_rumble_mode) {
    // Auto: Modern on every controller, the DualSense too; gt3 is GT3 original.
    CHECK(!gt3_rumble("auto") && !gt3_rumble("modern") && gt3_rumble("gt3"));
    CHECK(!gt3_rumble("")); // an unknown value reads as auto
    // Per player, auto by default; no device is no DualSense.
    InputManager input;
    CHECK(input.rumble_mode(0) == "auto" && input.rumble_mode(1) == "auto");
    CHECK(!input.dualsense(0) && !input.gt3_rumble(0));
    input.load(IniDocument::parse("[player1]\nrumble = GT3\n[player2]\nrumble = modern\n"));
    CHECK(input.rumble_mode(0) == "gt3" && input.gt3_rumble(0));
    CHECK(input.rumble_mode(1) == "modern" && !input.gt3_rumble(1));
    input.set_rumble_mode(1, "auto");
    IniDocument out;
    input.save(out);
    CHECK(out.get("player1", "rumble") == "gt3" && out.get("player2", "rumble") == "auto");
}

TEST(race_rumble_strength) {
    // Pure scaling: clamped to 0..2 and 0..255 per motor, rounded to nearest byte.
    const PadRumble same = scale_rumble(PadRumble{100, 200}, 1.0f);
    CHECK(same.small == 100 && same.large == 200);
    const PadRumble off = scale_rumble(PadRumble{100, 200}, 0.0f);
    CHECK(off.small == 0 && off.large == 0);
    const PadRumble half = scale_rumble(PadRumble{101, 200}, 0.5f);
    CHECK(half.small == 51 && half.large == 100);
    const PadRumble boosted = scale_rumble(PadRumble{100, 200}, 1.5f);
    CHECK(boosted.small == 150 && boosted.large == 255);
    const PadRumble neg = scale_rumble(PadRumble{100, 200}, -0.5f);
    CHECK(neg.small == 0 && neg.large == 0);
    const PadRumble hi = scale_rumble(PadRumble{100, 100}, 5.0f);
    CHECK(hi.small == 200 && hi.large == 200);
    const PadRumble nan = scale_rumble(PadRumble{100, 200}, std::nanf(""));
    CHECK(nan.small == 100 && nan.large == 200);
    // Scaling happens before phone vibration and before DualSense's 1.75x right-grip boost so lower strengths keep the ratio.
    CHECK(std::fabs(phone_vibration_strength(scale_rumble(PadRumble{160, 200}, 0.5f)) - 100 / 255.0f) < 1e-6f);
    CHECK(phone_vibration_strength(off) == 0.0f);
    const PadRumble ds = dualsense_rumble(scale_rumble(PadRumble{200, 100}, 0.5f));
    CHECK(ds.small == 175 && ds.large == 50);

    // Per player: default 1.00, clamped/rounded on load and set, round-trips cleanly.
    InputManager input;
    CHECK(input.rumble_strength(0) == 1.0f && input.rumble_strength(1) == 1.0f);
    input.load(IniDocument::parse("[player1]\nrumble_strength = 0.35\n[player2]\nrumble_strength = 5\n"));
    CHECK(std::fabs(input.rumble_strength(0) - 0.35f) < 1e-6f && input.rumble_strength(1) == 2.0f);
    input.load(IniDocument::parse("[player1]\nrumble_strength = -1\n[player2]\nrumble_strength = loud\n"));
    CHECK(input.rumble_strength(0) == 0.0f && input.rumble_strength(1) == 1.0f);
    // Loaded like the slider sets it: rounded to hundredths; not a number (nan, inf) falls back to 1.00.
    input.load(IniDocument::parse("[player1]\nrumble_strength = 0.354\n[player2]\nrumble_strength = nan\n"));
    CHECK(input.rumble_strength(0) == std::round(0.354f * 100.0f) / 100.0f && input.rumble_strength(1) == 1.0f);
    input.load(IniDocument::parse("[player1]\nrumble_strength = inf\n[player2]\nrumble_strength = -inf\n"));
    CHECK(input.rumble_strength(0) == 1.0f && input.rumble_strength(1) == 1.0f);
    input.set_rumble_strength(0, std::nanf(""));
    CHECK(input.rumble_strength(0) == 1.0f);
    input.set_rumble_strength(0, 0.354f);
    input.set_rumble_strength(1, 3.0f);
    IniDocument out;
    input.save(out);
    CHECK(out.get("player1", "rumble_strength") == "0.35" && out.get("player2", "rumble_strength") == "2.00");
}

namespace {
// What a virtual device's motors were sent (SDL_VirtualJoystickDesc's callbacks).
struct MotorLog {
    std::vector<std::pair<Uint16, Uint16>> rumble, triggers;
};
bool log_rumble(void* log, Uint16 low, Uint16 high) {
    static_cast<MotorLog*>(log)->rumble.emplace_back(low, high);
    return true;
}
bool log_triggers(void* log, Uint16 left, Uint16 right) {
    static_cast<MotorLog*>(log)->triggers.emplace_back(left, right);
    return true;
}
} // namespace

// Issue 200: back from another window, each pad's motors get their level written for real, however
// SDL's record of them reads, twice (0.1 s apart); a wheel gets nothing (rumble resets its force feedback).
TEST(rumble_resent_on_focus_gained) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) SKIP("no SDL gamepad subsystem");
    MotorLog pad_log, wheel_log;
    SDL_VirtualJoystickDesc pad_desc;
    SDL_INIT_INTERFACE(&pad_desc);
    pad_desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    pad_desc.name = "Test Rumble Pad";
    pad_desc.naxes = 6;
    pad_desc.nbuttons = 15;
    pad_desc.userdata = &pad_log;
    pad_desc.Rumble = log_rumble;
    pad_desc.RumbleTriggers = log_triggers;
    SDL_VirtualJoystickDesc wheel_desc = pad_desc;
    wheel_desc.type = SDL_JOYSTICK_TYPE_WHEEL;
    wheel_desc.name = "Test Rumble Wheel";
    wheel_desc.naxes = 3;
    wheel_desc.nbuttons = 10;
    wheel_desc.userdata = &wheel_log;
    const SDL_JoystickID pad = SDL_AttachVirtualJoystick(&pad_desc);
    const SDL_JoystickID wheel = SDL_AttachVirtualJoystick(&wheel_desc);
    CHECK(pad && wheel);
    if (pad && wheel) {
        InputManager in;
        in.set_device_filter(0, pad_desc.name); // player 1 on the pad, whatever else is connected
        in.set_background(true);                // no window has the focus here
        SDL_UpdateJoysticks();
        for (SDL_Event e; SDL_PollEvent(&e);) in.handle_event(e);
        in.update(1.0 / 60);
        in.set_rumble(0, PadRumble{100, 50});
        CHECK(!pad_log.rumble.empty() && pad_log.rumble.back() == std::make_pair(Uint16(50 * 257), Uint16(100 * 257)));
        in.set_rumble(0, PadRumble{}); // the stop the window's absence lost
        CHECK(pad_log.rumble.back() == std::make_pair(Uint16(0), Uint16(0)));
        pad_log = {};
        in.set_rumble(0, PadRumble{}); // SDL's record says stopped: nothing written
        CHECK(pad_log.rumble.empty());

        in.window_focus_gained();
        CHECK(pad_log.rumble.size() == 2 && pad_log.rumble.back() == std::make_pair(Uint16(0), Uint16(0)));
        CHECK(pad_log.triggers.size() == 2 && pad_log.triggers.back() == std::make_pair(Uint16(0), Uint16(0)));
        in.update(1.0 / 60); // the second round waits 0.1 s
        CHECK(pad_log.rumble.size() == 2);
        SDL_Delay(120);
        in.update(1.0 / 60);
        CHECK(pad_log.rumble.size() == 4 && pad_log.rumble.back() == std::make_pair(Uint16(0), Uint16(0)));
        CHECK(pad_log.triggers.size() == 4);
        in.update(1.0 / 60); // once
        CHECK(pad_log.rumble.size() == 4);

        in.set_rumble(0, PadRumble{100, 50}); // rumbling: the same level, written again
        pad_log = {};
        in.window_focus_gained();
        CHECK(pad_log.rumble.size() == 2 && pad_log.rumble.back() == std::make_pair(Uint16(50 * 257), Uint16(100 * 257)));
        // Scaled strength applies to both motors and is not applied twice when focus returns.
        in.set_rumble_strength(0, 0.5f);
        pad_log = {};
        in.set_rumble(0, PadRumble{100, 50});
        CHECK(!pad_log.rumble.empty() && pad_log.rumble.back() == std::make_pair(Uint16(25 * 257), Uint16(50 * 257)));
        pad_log = {};
        in.window_focus_gained();
        CHECK(pad_log.rumble.size() == 2 && pad_log.rumble.back() == std::make_pair(Uint16(25 * 257), Uint16(50 * 257)));
        in.set_rumble_strength(0, 0.0f);
        pad_log = {};
        in.set_rumble(0, PadRumble{100, 50});
        CHECK(!pad_log.rumble.empty() && pad_log.rumble.back() == std::make_pair(Uint16(0), Uint16(0)));
        in.set_rumble_strength(0, 1.0f);
        in.set_rumble(0, PadRumble{});
        CHECK(wheel_log.rumble.empty() && wheel_log.triggers.empty());
        in.set_background(false);
    }
    if (wheel) SDL_DetachVirtualJoystick(wheel);
    if (pad) SDL_DetachVirtualJoystick(pad);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}
