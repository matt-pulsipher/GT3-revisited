#pragma once

#include "input/bindings.h"
#include "input/force_feedback.h"
#include "platform/device_tilt.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_haptic.h>

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r {

class IniDocument;

// Owns physical input devices and turns them into virtual DualShock 2
// states, one per player. Configuration lives in the main config file:
//
//   [player1]
//   controller = auto        ; auto, part of a device name ("DualSense"), or keyboard (only)
//   keyboard = on            ; the keyboard also drives the player
//   phone_vibration = off    ; Android: rumble on the device's own motor (see below)
//   rumble = auto            ; race rumble: auto | modern | gt3 (see gt3_rumble)
//   rumble_strength = 1.00   ; race rumble strength: 0..2 (0: off; see scale_rumble)
//
//   race = modern            ; race controls layout: modern | gt3 (the original)
//
//   [player1.bindings]       ; optional; the pad's inputs, replacing its layout's
//   Cross = pad.south
//
//   [player1.race]           ; optional; the pad's race inputs, replacing the race layout's
//   Cross = pad.righttrigger curve=1.4                     ; Cross = accelerate
//
//   [player1.wheel.bindings] / [player1.wheel.race]        ; the same for a wheel
//   [player1.keyboard.bindings] / [player1.keyboard.race]  ; the keyboard's, whatever the controller
//
//   [input]
//   background = off         ; desktop: controllers also work while another window is in front
//
// The kind of device in use (DeviceKind) picks the controller's bindings (PlayerBindings). Older
// configs chose them with `preset` (racing / classic / wheel / keyboard) and `device`; load()
// reads them once and save() still writes them for older builds. See docs/INPUT.md.

// Phone vibration ([player1] phone_vibration, off by default): player 1's rumble goes to the
// phone's or tablet's own vibration motor only while the device driving them has no rumble motor
// of its own (built-in handheld controls, touch, a controller without motors). A controller that
// can rumble always rumbles itself and the phone stays still.
bool use_phone_vibrator(bool enabled, int player, bool device_rumbles);
// The rumble as one motor's strength 0..1: the stronger motor's level.
float phone_vibration_strength(const PadRumble& r);
// The rumble a DualSense is sent: it plays the small motor (the right grip) much lighter than the large one, so
// the small motor's level is raised 1.75 times (at most full).
PadRumble dualsense_rumble(const PadRumble& r);
// Scales both motors by [playerN] rumble_strength (clamped to 0..kRumbleStrengthMax, not a number: 1; each
// motor to 0..255).
PadRumble scale_rumble(const PadRumble& r, float strength);

// The race rumble ([playerN] rumble; race::RumbleModel): "gt3" GT3 original, "modern" ours, "auto"
// (the default, or anything else) Modern on every controller.
bool gt3_rumble(std::string_view mode);

// A steering wheel: one SDL identifies, or, as SDL only lists the wheels it knows, a joystick SDL
// has no type for with a wheel's forces (ForceFeedback::has_wheel_forces; public issue 134: a
// Simucube 3 is its Link Hub to the PC, an unlisted device, and read as a stick). A gamepad SDL maps
// never is: its type says so.
bool is_wheel(SDL_JoystickType type, bool wheel_forces);

// A Logitech G29, G27 or G25 driven by SDL's own Logitech driver over USB (`driver`: the joystick
// GUID's driver byte, 'h' for SDL's USB drivers; macOS, Linux and Android use it, Windows doesn't).
// That driver sends the pedals as axes 2 gas, 3 brake, 1 clutch.
bool logitech_driver_pedals(u16 vendor, u16 product, u8 driver);
// The SDL axis the game reads as joystick axis `axis` of such a wheel: the pedals in the order
// Windows gives them (1 gas, 2 brake, 3 clutch), the wheel preset's, so a binding means the same
// pedal everywhere.
int logitech_driver_axis(int axis);

// What a device is to Auto: a wheel SDL lists, a wheel only by its forces (is_wheel; it may be a
// Link Hub with just pedals on it), a gamepad SDL maps, the VR controllers' gamepad, or any other
// joystick (flight sticks, but also odd HID devices such as some keyboards, mice and macro pads).
enum class AutoRank : u8 { Wheel, LikelyWheel, Gamepad, VrControllers, Other };
// An "auto" player's device among the ones no other player has, in connection order: the first
// of the best rank, or `own` (the one the player had before; -1: none) when it has that rank too.
// -1 = none.
int pick_auto_device(const std::vector<AutoRank>& devices, int own = -1);
// The kind of a player's device: none connected is the keyboard's; a gamepad SDL maps the pad's;
// a wheel (is_wheel, or `named_wheel`: the device the player named was a 0.3 `preset = wheel`'s)
// the wheel's; any other joystick has no default bindings.
DeviceKind device_kind(bool connected, bool gamepad, bool wheel, bool named_wheel);

// Which connected devices (in connection order) other players' tagged bindings use (`tags`):
// Auto never hands those to this player.
std::vector<bool> reserved_devices(const std::vector<DeviceId>& devices, const std::vector<std::string>& tags);

// Player 1 can drive the menus with what is there: a readable input confirms (Cross) and one moves
// (Up / Down, or the left stick's Y). `pad`, `joystick`, `keys`: a gamepad, another joystick, a
// keyboard that drives player 1 is there. When not, the menus read any_device_pad() (menu_pad).
bool menus_drivable(const Profile& menu, bool pad, bool joystick, bool keys);

// Several pads as one, for menus any device drives (InputManager::any_device_pad): a button is
// down when it is down on any of them (the strongest pressure), and each axis comes from the pad
// holding it furthest from rest, so two sticks never cancel out.
PadState merge_pads(const std::vector<PadState>& pads);

class InputManager {
public:
    static constexpr int kMaxPlayers = 2; // GT3 supports 2-player split screen

    InputManager();
    ~InputManager();

    void load(const IniDocument& config);
    void save(IniDocument& config) const;

    void handle_event(const SDL_Event& e);
    void update(double dt); // call once per frame

    void set_photo_mode(bool active);
    const Profile* photo_bindings() const { return photo_mode_ ? &photo_ : nullptr; }
    const PadState& pad(int player) const { return players_[player].state; }
    // The pad a race reads while driving: buttons in GT3's race meaning (race_action_name),
    // driven by the player's race layout. With the "gt3" layout it reads pad()'s bindings (its
    // pedals press from the race's own threshold; the steering curve).
    const PadState& race_pad(int player) const { return players_[player].race_state; }
    // Player 1's pad merged with every connected gamepad read with the pad layout's buttons and
    // the keyboard's default keys that aren't already driving player 1's menu pad (all of them
    // if the keyboard is off). Settings reads it (Screen::menu_input_any_device), so controls
    // that leave player 1 without a working controller can always be changed back.
    const PadState& any_device_pad() const { return any_pad_; }
    // What the menus outside races read for player 1 (ours and the game's): their pad, or
    // any_device_pad() while nothing player 1 has can drive the menus (menus_drivable), so no
    // controller choice or bindings can leave the game without a way back to Settings.
    const PadState& menu_pad() const { return menu_rescue_ ? any_pad_ : players_[0].state; }
    // Extra input merged into a player's pad on the next update(): buttons
    // are OR'ed (pressure: the stronger wins), axes are added. Used by the
    // on-screen touch controls; a state with connected=false is ignored.
    void set_overlay(int player, const PadState& overlay) { players_[player].overlay = overlay; }
    // Device/controller roll for this player, -1..1 = full lock (the `tilt` source).
    float tilt(int player) const { return players_[player].tilt; }
    // The same roll unclamped, in radians (the touch controls normalize it by their own range).
    float tilt_roll(int player) const { return players_[player].tilt_roll; }
    void set_rumble(int player, const PadRumble& rumble);
    // Phone vibration (see use_phone_vibrator). Available on Android, where SDL exposes the
    // device's vibrator as a haptic device.
    static bool phone_vibration_available();
    bool phone_vibration() const { return phone_vibration_; }
    void set_phone_vibration(bool on);
    // [playerN] rumble (auto | modern | gt3), [playerN] rumble_strength (0..2, applied in set_rumble
    // to both motors after shaping, leaving triggers and wheel force feedback on at 0), whether the
    // player's device is a DualSense (Modern's mix for it), and whether their race rumble is GT3 original.
    static constexpr float kRumbleStrengthMax = 2.0f;
    const std::string& rumble_mode(int player) const { return players_[player].rumble_mode; }
    void set_rumble_mode(int player, std::string mode) { players_[player].rumble_mode = std::move(mode); }
    float rumble_strength(int player) const { return players_[player].rumble_strength; }
    void set_rumble_strength(int player, float strength);
    bool dualsense(int player) const;
    bool gt3_rumble(int player) const { return gt3r::gt3_rumble(players_[player].rumble_mode); }
    // Driving feedback for this frame (call every frame while driving):
    // DualSense brake-trigger resistance and ABS pulse and throttle-trigger
    // edge-of-grip buzz, the same on Xbox impulse triggers, wheel spring + steering force. Effects stop by
    // themselves ~0.25 s after the last call, or at once with stop_force_feedback. See docs/INPUT.md "Force
    // feedback".
    void set_force_feedback(int player, const ForceFeedbackState& state);
    void stop_force_feedback(int player) { players_[player].ffb_age = 1e9; }
    const ForceFeedbackConfig& ffb_config() const { return ffb_.config(); }
    void set_ffb_config(const ForceFeedbackConfig& c) { ffb_.configure(c); }

    // [input] xbox_driver (Windows): "rawinput", the default, reads Xbox pads through SDL's RAWINPUT driver,
    // which plays their impulse triggers (through Windows.Gaming.Input, once a button was pressed); "xinput"
    // through XInput, which has no trigger motors. SDL takes it at start: App::init reads xbox_rawinput(cfg)
    // before SDL_Init; a change applies after a restart.
    static bool xbox_rawinput(const IniDocument& cfg);
    bool xbox_rawinput() const { return xbox_rawinput_; }
    void set_xbox_rawinput(bool on) { xbox_rawinput_ = on; }
    // [input] background (desktop, off by default): controllers, wheels and joysticks keep
    // driving the game while none of its windows has the focus (another window in front, as on
    // a second monitor). SDL drops their input otherwise; the keyboard and mouse need the window
    // either way. VR builds always read them (App::init: the headset's window never has focus).
    bool background() const { return background_; }
    void set_background(bool on);
    // On: controllers are read in the background whatever the setting, until held off again
    // (macOS: a file dialog's sheet takes the window's focus while the page waits for it).
    void hold_background(bool on);
    // Whether controllers drive the game while its window lacks the focus now: the setting, the hold, or a
    // VR build (always).
    bool reads_background() const;
    // Desktop: the game's window has the focus again (App::event). Each controller's motors get the
    // level they should play now, sent so that it really reaches the device, and again 0.1 s later
    // (ours): SDL writes a rumble level to a device only when it changes, and a stop sent while the
    // window was away can be lost (Windows), which left a pad rumbling after the player came back.
    // Not wheels (rumble resets a wheel's force feedback) nor the VR controllers.
    void window_focus_gained();

    // The kind of device driving the player now; it picks the controller's bindings.
    DeviceKind kind(int player) const { return players_[player].kind; }
    // The menu bindings in use: the controller's (for the kind in use) and the keyboard's.
    const Profile& profile(int player) const { return players_[player].menu; }
    // One set of them, as in use (PlayerBindings::set); `race`: the race controls'.
    const Profile& bindings(int player, bool race, BindingSet set) const {
        return players_[player].bindings.set(players_[player].kind, race, set);
    }
    bool is_custom(int player) const;  // custom menu bindings in use
    void reset_bindings(int player); // the layout chosen; custom bindings kept
    // Custom bindings kept (in use or not) and chosen again (PlayerBindings::use_custom).
    bool has_custom(int player, bool race) const;
    void use_custom(int player, bool race);
    // Edits (PlayerBindings::bind): the source's own set takes it, the other keeps its bindings.
    // Saved to [playerN.bindings] (the pad's), [playerN.wheel.bindings], [playerN.keyboard.bindings].
    // `rest`: where a captured axis rested (CapturedInput), so a pedal reads over its whole travel.
    bool bind(int player, const PadTarget& target, const InputSource& source, bool replace,
              float rest = 0.0f); // PlayerBindings::bind
    void clear_target(int player, const PadTarget& target, BindingSet set);
    // Race controls (see make_race_preset), one layout per player for whichever kind is in use.
    // Editing a race binding makes that set's race bindings custom ([playerN.race] ...); under
    // "gt3" it starts from the menu bindings.
    const std::string& race_layout(int player) const { return players_[player].bindings.race_layout; }
    void set_race_layout(int player, std::string_view layout);
    bool race_uses_menu_pad(int player) const { return players_[player].race_reads_menu; }
    bool is_race_custom(int player) const;
    const Profile& race_profile(int player) const; // the effective one (gt3: the menu profile)
    bool bind_race(int player, const PadTarget& target, const InputSource& source, bool replace, float rest = 0.0f);
    // After binding a race key, offer to remove just that key from another steering row.
    std::optional<PadTarget> steering_conflict(int player, const PadTarget& target, const InputSource& source) const;
    void remove_race_key(int player, const PadTarget& target, const InputSource& source);
    void clear_race_target(int player, const PadTarget& target, BindingSet set);
    std::string device_name(int player) const; // "Keyboard" (or "No device") without one
    // Races steer with GT3's wheel path: the device Steer (LX) is bound to is a wheel (a tagged
    // binding's device, otherwise the Controller, also when it maps as a gamepad).
    bool wheel_steering(int player) const;
    // [playerN] steering_curve / wheel_steering_curve: the race's steering is curved_steering(x,
    // curve) (1: as far as the player steers; above 1 finer near the centre, below 1 quicker off it;
    // full lock stays at the end). A wheel (wheel_steering) has its own; these get and set the one
    // in use.
    static constexpr float kSteeringCurveMin = 0.1f, kSteeringCurveMax = 2.5f;
    float steering_curve(int player) const { return steering_curve(players_[player]); }
    void set_steering_curve(int player, float curve);
    // |x|^curve eased at the centre, sign kept: ((|x| + 0.1)^curve - 0.1^curve) / (1.1^curve -
    // 0.1^curve). A plain power below 1 starts infinitely steep: a wheel's least movement off the
    // centre swung the steering, and its force feedback with it (it oscillated at rest, issue 134).
    // Here the centre is at most ~3.7 times linear (curve 0.1).
    static float curved_steering(float x, float curve);
    // [playerN] steering_deadzone / wheel_steering_deadzone: how far Steer's stick or wheel axis
    // moves off the centre before the race steers (a fraction of its range; in races this takes the
    // place of those bindings' `deadzone`, the menus keep theirs). A wheel (wheel_steering) has its
    // own; these get and set the one in use.
    static constexpr float kSteeringDeadzoneMax = 0.3f;
    float steering_deadzone(int player) const { return steering_deadzone(players_[player]); }
    void set_steering_deadzone(int player, float deadzone);
    // Ours: [playerN] clutch_engaged / clutch_grip: where on the Clutch binding's travel the race's clutch takes up, as how
    // far it is pressed in (0 released .. 1 all the way). Up to clutch_engaged the clutch is fully engaged; from clutch_grip
    // fully open (it starts to grip there as the pedal comes out); between, it slips. At least kClutchGapMin apart: setting
    // one past the other pushes the other along. Defaults 0 and 1: the whole travel.
    static constexpr float kClutchGapMin = 0.05f;
    float clutch_engaged(int player) const { return players_[player].clutch_engaged; }
    float clutch_grip(int player) const { return players_[player].clutch_grip; }
    void set_clutch_engaged(int player, float v);
    void set_clutch_grip(int player, float v);
    // How far the clutch is let out of engagement (0 engaged .. 1 open) with the pedal pressed in `pressed` (0..1).
    static float clutch_travel(float pressed, float engaged, float grip);
    // Ours, computers only: [playerN] mouse_steering steers races with the mouse, as a wheel, by where
    // the cursor is across the game's window (its middle is straight ahead): `off` (the default),
    // `steer`, or `pedals` (steer, and the left button accelerates, the right one brakes). It adds to
    // the race controls in use, whatever the layout; the menus never read it. [playerN]
    // mouse_steering_width: the part of the window's width from full lock left to full lock right
    // (0.1..1, default 0.5). The `mouse.x` / `mouse.y` sources read the same place.
    enum class MouseSteering : u8 { Off, Steer, Pedals };
    static constexpr float kMouseWidthMin = 0.1f, kMouseWidthMax = 1.0f;
    MouseSteering mouse_steering(int player) const { return players_[player].mouse_steering; }
    void set_mouse_steering(int player, MouseSteering m);
    float mouse_steering_width(int player) const { return players_[player].mouse_width; }
    void set_mouse_steering_width(int player, float width);
    bool any_mouse_steering() const; // a player steers with the mouse (App keeps its cursor in view)
    // [playerN] controller: "auto" (pick_auto_device), part of a device name (any device,
    // whatever its type), or kKeyboardOnly. Reassigns devices.
    static constexpr const char* kKeyboardOnly = "keyboard";
    const std::string& device_filter(int player) const { return players_[player].device_filter; }
    void set_device_filter(int player, std::string filter);
    bool keyboard_only(int player) const { return players_[player].device_filter == kKeyboardOnly; }
    // [playerN] keyboard: whether the keyboard also drives this player (always with Keyboard only).
    bool keyboard_enabled(int player) const { return players_[player].keyboard; }
    void set_keyboard(int player, bool on) { players_[player].keyboard = on; }
    // Player 1 with the keyboard off but bindings only the keyboard can drive (no device in use,
    // custom bindings with no controller source, or a wheel SDL doesn't list on the wheel layout,
    // whose button numbers are a guess): the keyboard still drives them, so the game can't be left
    // with no way to control it.
    bool keyboard_fallback(int player) const;
    // The keyboard drives this player: enabled, Keyboard only, or the fallback above.
    bool keyboard_active(int player) const {
        return players_[player].keyboard || keyboard_only(player) || keyboard_fallback(player);
    }
    // Names of the connected gamepads, wheels and joysticks.
    std::vector<std::string> device_names() const;
    // Human label for a source on this player's device (e.g. "Cross" on a
    // PlayStation pad, "A" on Xbox, "Right paddle").
    std::string describe(int player, const InputSource& src) const;
    // The player's Controller as SDL maps it as a gamepad (its type and face button labels pick
    // the button prompts, app/button_prompts.h); null for the keyboard, wheels and joysticks.
    SDL_Gamepad* gamepad(int player) const;
    // The last input pressed was a keyboard key (false after a controller's button, d-pad or
    // stick): the button prompts show keys while the player uses the keyboard.
    bool last_input_was_key() const { return last_input_key_; }

    // Ours: the player's chords for actions beyond the pad's buttons (bindings.h PadAction),
    // saved in [playerN.actions]. Pressed: the chord went down in the last update() (once per
    // press); held: it is down. A chord that is down takes its inputs from the player's pads, each
    // until it is let go (bindings.h Chord).
    const ActionBindings& actions(int player) const { return players_[player].actions; }
    void bind_action(int player, PadAction a, const Chord& c, bool replace) {
        players_[player].actions.bind(a, c, replace);
        players_[player].chord_down[size_t(a)].clear(); // held now: fires on the next press
    }
    void clear_action(int player, PadAction a, BindingSet s) {
        players_[player].actions.clear(a, s);
        players_[player].chord_down[size_t(a)].clear();
    }
    bool action_pressed(int player, PadAction a) const { return players_[player].actions_pressed & (1u << unsigned(a)); }
    bool action_held(int player, PadAction a) const { return players_[player].actions_held & (1u << unsigned(a)); }
    // A label for a chord on this player's device ("Select + R1"), describe()'s names joined.
    std::string describe(int player, const Chord& c) const;

    // Chord capture (Settings): the inputs pressed from now on, one set only (keys, or the
    // controllers'), until all of them are let go; poll_chord() returns them once. Esc or Back
    // before any other input cancels (capturing() turns false, nothing returned).
    void begin_chord_capture(int player = 0);
    std::optional<Chord> poll_chord();
    // The inputs held down so far in a chord capture.
    const std::vector<InputSource>& chord_so_far() const { return chord_inputs_; }

    // Remap support: arms capture; the next deliberate input on any device is returned once by
    // poll_capture(). Esc and Android Back cancel it instead (capturing() turns false, nothing
    // returned). Mouse buttons aren't captured.
    // `player`: an input from another device than that player's Controller is tagged with it
    // (InputSource::device); their own Controller's stays untagged.
    void begin_capture(int player = 0);
    void cancel_capture() {
        capturing_ = chord_capture_ = false;
        chord_inputs_.clear();
    }
    bool capturing() const { return capturing_; }
    // The input poll_capture() returns, and where an axis rested before it moved (-1..1; 0 for
    // anything else).
    struct CapturedInput {
        InputSource source;
        float rest = 0.0f;
    };
    std::optional<CapturedInput> poll_capture();

private:
    struct Device {
        SDL_JoystickID id = 0;
        SDL_Gamepad* gamepad = nullptr;   // set when SDL recognizes a gamepad
        SDL_Joystick* joystick = nullptr; // always set
        std::string name;
        bool has_accel = false;
        bool wheel = false; // is_wheel (Auto takes it first)
        bool listed_wheel = false; // SDL identifies it (not its forces alone)
        bool logitech_pedals = false; // logitech_driver_pedals: joystick axes read through logitech_driver_axis
        bool vr_pad = false; // the VR controllers' gamepad (xr::Session; Auto takes a real pad before it)
        u32 moved_axes = 0; // axes seen away from where they started (note_moved_axes)
        bool dualsense = false; // a PlayStation 5 controller (Modern rumble's mix for it, dualsense_rumble)
        std::string serial, path; // for device tags (DeviceId); empty when not reported
    };
    struct Player {
        std::string device_filter = "auto"; // [playerN] controller
        std::string wheel_device; // [playerN] wheel_device: a named device that is a wheel (0.3 preset = wheel)
        bool keyboard = true;
        std::string rumble_mode = "auto"; // [playerN] rumble
        float rumble_strength = 1.0f;     // [playerN] rumble_strength
        float steering_curve = 1.0f, wheel_steering_curve = 1.0f; // [playerN]
        float steering_deadzone = kStickDeadzone, wheel_steering_deadzone = 0.0f; // [playerN]
        float clutch_engaged = 0.0f, clutch_grip = 1.0f;                          // [playerN]
        MouseSteering mouse_steering = MouseSteering::Off; // [playerN] mouse_steering
        float mouse_width = 0.5f;                          // [playerN] mouse_steering_width
        Profile mouse;                                     // its race bindings (refresh)
        std::vector<float> mouse_ramps;                    // parallel to them
        SDL_JoystickID device = 0; // 0 = none
        // Auto's device as a tag: it is theirs again when it comes back after dropping out, also
        // when another took its place meanwhile (assign_devices).
        std::string auto_device;
        DeviceKind kind = DeviceKind::Keyboard; // of `device` (assign_devices)
        PlayerBindings bindings;
        Profile menu, race; // in use: both sets for `kind` together (refresh)
        bool race_reads_menu = false; // "gt3" with nothing custom: the race reads the menu profile
        PadState state;
        std::vector<float> ramp_values; // parallel to the menu profile's bindings
        std::vector<float> race_ramps;  // parallel to the race pad's bindings
        PadState race_state;
        PadRumble rumble;
        float tilt = 0.0f;      // roll / 45 degrees, clamped: the `tilt` source
        float tilt_roll = 0.0f; // the same roll unclamped, in radians (touch steering)
        platform::RollFilter tilt_filter; // the roll's smoothing: sensor jitter
        PadState overlay; // set_overlay()
        ActionBindings actions;
        u8 actions_held = 0, actions_pressed = 0; // bit (1 << PadAction)
        std::array<std::vector<bool>, kPadActionCount> chord_down; // per chord, last update()
        std::vector<InputSource> chord_taken; // inputs of chords down, kept off the pads until let go
        ForceFeedbackState ffb;
        double ffb_age = 1e9; // seconds since set_force_feedback()
    };

    void add_device(SDL_JoystickID id);
    void remove_device(SDL_JoystickID id);
    // The SDL axis behind joystick axis `a` of a device (logitech_driver_axis for its pedals).
    static int sdl_axis(const Device& d, int a) { return d.logitech_pedals ? logitech_driver_axis(a) : a; }
    void assign_devices();
    const Device* find_device(SDL_JoystickID id) const;
    std::vector<DeviceId> device_ids() const; // the connected devices, for device tags
    // InputSource::device: the device a tag names; never `controller` (the player's own device),
    // whose inputs are untagged.
    const Device* find_tagged(const std::string& tag, SDL_JoystickID controller = 0) const;
    std::string tag_of(SDL_JoystickID id) const;
    std::string capture_tag(SDL_JoystickID id) const; // empty for the capturing player's Controller
    const Device* tagged_steering(const Player& p) const; // a tagged wheel Steer is bound to
    bool wheel_source(const Player& p, const InputSource& source) const; // a wheel's axis
    void note_moved_axes();
    bool idle_centred(const Player& p, const Device* dev, const InputSource& source) const;
    bool wheel_steering(const Player& p) const;
    float steering_curve(const Player& p) const;
    float steering_deadzone(const Player& p) const;
    // The source's value, or nothing when it can't be read: its device, axis, button or hat
    // isn't connected, or it is a key (or mouse button) and `keyboard` is off.
    std::optional<float> read_source(const Player& p, const Device* dev, bool keyboard, const InputSource& src) const;
    void refresh(Player& p); // menu, race and race_reads_menu after a change of kind or bindings
    void evaluate(Player& p, double dt);
    // `keyboard`: keys and mouse buttons drive `out` (a player's keyboard_active). `race`: the race
    // pad (a pedal presses from kRacePedalPress, not the menus' threshold).
    void evaluate_profile(const Player& p, const Device* dev, bool keyboard, const Profile& prof,
                          std::vector<float>& ramps, PadState& out, double dt, bool race = false) const;
    void evaluate_any_device(double dt); // any_device_pad()
    // The chords (actions_held / actions_pressed) and the inputs they take (chord_taken), from the
    // sources as they are: before evaluate(), which leaves the taken inputs out.
    void evaluate_actions(Player& p, bool keyboard);
    bool chord_takes(const Player& p, const InputSource& source) const;
    // A chord capture's new input (from an event or a moved axis), if it fits the chord.
    void add_chord_input(const InputSource& s);
    void update_chord_capture();
    void update_tilt(Player& p, const Device* dev, double dt);
    void update_mouse(); // mouse_axis_: where the cursor is in the focused window
    // SDL trigger axis bound to a pedal (Square the brake, Cross the throttle), or -1.
    int pedal_trigger(const Player& p, PadButton pedal) const;
    void vibrate_phone(float strength);       // 0 stops it
    void apply_background() const;            // SDL's background hint: background_ or background_held_
    void resend_rumble();                     // window_focus_gained's writes

    std::vector<Device> devices_;
    std::array<Player, kMaxPlayers> players_;
    PadState any_pad_; // any_device_pad()
    bool menu_rescue_ = false; // menu_pad()
    bool photo_mode_ = false;
    Profile photo_;
    Profile fallback_keys_; // default keys not bound on player 1's menu pad
    std::vector<float> any_ramps_; // its keyboard bindings' ramps
    SDL_Sensor* device_accel_ = nullptr; // phone/tablet accelerometer
    ForceFeedback ffb_;
    double time_ = 0;
    bool phone_vibration_ = false;
    bool background_ = false;      // [input] background
    std::optional<float> mouse_axis_[2]; // the `mouse.x` / `mouse.y` sources; none without the window's focus
    bool xbox_rawinput_ = true;    // [input] xbox_driver
    bool background_held_ = false; // hold_background()
    Uint64 rumble_resend_at_ = 0;  // SDL_GetTicks() of window_focus_gained's second round (0: none)
    SDL_Haptic* vibrator_ = nullptr; // the device's own motor, opened on first use
    bool vibrator_tried_ = false;
    float vibrator_level_ = 0;      // strength last sent (0 = stopped)
    double vibrator_sent_ = -1e9;   // time_ it was sent
    // Keys pressed since the last update(), so a press and release within one
    // frame (fast taps, Android's back key, injected events) still registers.
    std::vector<bool> key_latch_;

    bool capturing_ = false;
    bool last_input_key_ = false; // last_input_was_key
    bool chord_capture_ = false; // capturing_ is on for a chord (begin_chord_capture)
    std::vector<InputSource> chord_inputs_;
    std::optional<Chord> captured_chord_;
    int capture_player_ = 0;
    std::optional<InputSource> captured_;
    float captured_rest_ = 0.0f; // CapturedInput::rest
    std::vector<std::pair<SDL_JoystickID, std::vector<float>>> capture_baseline_;
};

} // namespace gt3r
