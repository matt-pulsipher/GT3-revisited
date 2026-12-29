#pragma once

#include "input/virtual_pad.h"

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gt3r {

class IniDocument;

// On-screen touch controls for phones and tablets without a controller.
//
// TouchControls is pure logic: it tracks fingers in UI coordinates
// (Ui::kWidth x Ui::kHeight, the same space screens draw in) and produces a
// virtual DualShock 2 state that InputManager merges into player 1 (see
// InputManager::set_overlay). Drawing lives in src/app/screen_touch_overlay.*.
//
// Configuration, [touch] in config.ini (see docs/INPUT.md):
//   mode       = auto      ; auto: shown after a touch, hidden on pad/keyboard input; on; off
//   steering   = drag      ; drag (left half of the screen), tilt (device accelerometer) or
//                          ; buttons (Left / Right: the race pad's d-pad, GT3's digital steering)
//   pedals     = position  ; position: higher on the pedal = more pressure; area: touch
//                          ; pressure/size from the screen; full: always 100 %
//   pedal_min  = 0.35      ; pressure at the bottom of a pedal (position mode)
//   steer_range = 0.14     ; drag distance for full lock, as a fraction of the 640-unit UI width
//   look       = drag      ; drag: a finger put down on the open screen, clear of the controls,
//                          ; looks around (the race pad's right stick; let go: ahead); off
//   tilt_range = 45        ; tilt steering: degrees of roll for full lock
//   tilt_deadzone = 0.04   ; tilt steering deadzone (fraction of full lock)
//   opacity    = 0.5       ; 0.05..1
//   size       = 1.0       ; control size multiplier (0.6 .. 1.6)
//   left_handed = off      ; mirror the layout (pedals on the left)
//   drive.gas  = right 40 bottom 66 size 1.2 ; a control moved / resized / hidden in the
//   menu.dpad  = hidden                      ; layout editor (TouchPlacement)
//   drive.music = shown                      ; the song buttons, shown though hidden by default
//   drive.extra = right 20 bottom 150        ; an app's extra button (set_extra_button), placed like the rest
//   drive.ghost = left 60 top 40             ; the ghost and racing line buttons (set_switches): drive.ghost, drive.line
//
// The Photo layout (ours, a paused replay's photo mode, app/screen_race_photo.cpp): a left stick
// (the pad's left stick: the camera's moves), UP / DOWN (R2 / L2: its height) with the roll
// buttons beside them, SAVE (Cross), BACK (Circle) and MENU (the camera menu: its rows, follow and
// shutter, each between < and >, while set_photo_menu shows it), and the crosshair in the game
// area's centre, a focus button the screen draws itself; a finger on the open screen aims the view
// and two pinch its zoom (take_gesture).
enum class TouchLayout : u8 { None, Menu, Driving, Photo };

// Ours: the Photo layout's gestures since the last take_gesture(), UI units. One finger on the
// open screen drags (`drag_x`, `drag_y`: how far it moved); two pinch (`pinch`: their distance now
// over before, > 1 spreading them).
struct TouchGesture {
    float drag_x = 0, drag_y = 0;
    float pinch = 1;
    bool any() const { return drag_x != 0 || drag_y != 0 || pinch != 1; }
};

// Ours: what a touch control does besides pressing the pad: the driving layout's song buttons
// (the race's Previous / Next song, as the controls' chords do), and its ghost and racing line
// buttons (set_switches): each shown or hidden.
// The Photo layout's (photo mode's): focus at the crosshair, the camera menu shown / hidden, its
// rows' < and >, and the roll left / right (held).
enum class TouchAction : u8 {
    None, PreviousSong, NextSong,
    Focus, PhotoMenu, FollowPrev, FollowNext, ShutterPrev, ShutterNext, RollLeft, RollRight,
    AspectPrev, AspectNext, GridPrev, GridNext, AperturePrev, ApertureNext, OrientationPrev, OrientationNext,
    Ghost, Line
};
// The camera menu's rows (TouchControls::set_photo_menu, in this order): each row's < and >.
constexpr TouchAction kPhotoMenuActions[][2] = {{TouchAction::FollowPrev, TouchAction::FollowNext},
                                                 {TouchAction::ShutterPrev, TouchAction::ShutterNext},
                                                 {TouchAction::AperturePrev, TouchAction::ApertureNext},
                                                 {TouchAction::AspectPrev, TouchAction::AspectNext},
                                                 {TouchAction::OrientationPrev, TouchAction::OrientationNext},
                                                 {TouchAction::GridPrev, TouchAction::GridNext}};

// Ours: which of the driving layout's ghost and racing line buttons are there (TouchControls::set_switches),
// and whether what each switches is hidden now: the button is drawn gray.
struct TouchSwitches {
    bool ghost = false, line = false;
    bool ghost_off = false, line_off = false;
    bool operator==(const TouchSwitches&) const = default;
};

// Rectangle in UI units (Ui::kWidth x Ui::kHeight space).
struct TouchRect {
    float x = 0, y = 0, w = 0, h = 0;
};

// A control (or group of controls, e.g. the four face buttons) moved, resized or hidden in
// the layout editor (Settings -> Touch -> Customize layout). Positions are where the group's
// centre sits in the right-handed layout (left_handed mirrors them), measured from the edges
// of the area the controls keep to (the screen less its margin, cutouts and rounded corners),
// so a layout carries over to screens of other shapes:
//   x: `x` units in from the left or right edge, or from the screen's centre line (+ = right)
//   y: `y` units in from the top or bottom edge
// (a control may sit closer to the screen's edge than that area, up to the edge itself)
// Saved as `[touch] <key> = [left|center|right <x> top|bottom <y>] [size <scale>] [hidden]`.
struct TouchPlacement {
    enum class AnchorX : u8 { Default, Left, Centre, Right }; // Default: where the layout puts it
    enum class AnchorY : u8 { Top, Bottom };
    AnchorX ax = AnchorX::Default;
    AnchorY ay = AnchorY::Bottom;
    float x = 0, y = 0;
    float scale = 1.0f; // on top of TouchConfig::size
    bool hidden = false;
    bool shown = false; // shown though hidden by default (TouchConfig::default_hidden)

    static constexpr float kMinScale = 0.5f, kMaxScale = 2.0f;
    bool moved() const { return ax != AnchorX::Default; }
    bool is_default() const { return !moved() && scale == 1.0f && !hidden && !shown; }
    bool operator==(const TouchPlacement&) const = default;
    static TouchPlacement parse(std::string_view s);
    std::string to_string() const;
};

struct TouchConfig {
    enum class Mode : u8 { Auto, On, Off };
    enum class Steering : u8 { Drag, Tilt, Buttons };
    enum class Pedals : u8 { Position, Area, Full };

    Mode mode = Mode::Auto;
    Steering steering = Steering::Buttons;
    Pedals pedals = Pedals::Position;
    float pedal_min = 0.35f;
    float steer_range = 0.14f;
    bool look = true; // [touch] look = drag
    float tilt_range = 45.0f;  // degrees of roll for full lock (tilt steering)
    float tilt_deadzone = 0.04f;
    float opacity = 0.5f;
    float size = 1.0f;
    bool left_handed = false;
    // Edited controls by key ("drive.gas", TouchControls::Widget::key); the rest keep the
    // default layout. Never holds a default placement.
    std::map<std::string, TouchPlacement, std::less<>> placements;

    // The placement of `key` (a default one when the control was never edited).
    TouchPlacement placement(std::string_view key) const;
    // Sets (or with a default placement drops) `key`'s placement.
    void set_placement(std::string_view key, const TouchPlacement& p);
    // A control left out unless shown in the layout editor: the song buttons (drive.music), so the
    // driving layout has no more controls than the race needs.
    bool default_hidden(std::string_view key) const;
    // Whether `key` is hidden: hidden in the editor, or hidden by default and never shown.
    bool hidden(std::string_view key) const;
    // Drops every placement of a layout ("drive." or "menu." keys).
    void reset_placements(TouchLayout layout);
    bool customized(TouchLayout layout) const;

    static TouchConfig load(const IniDocument& ini);
    void save(IniDocument& ini) const;
};

class TouchControls {
public:
    // What the overlay draws. Coordinates are UI units; circles use (x, y) as
    // the centre and w as the radius.
    struct Widget {
        enum class Kind : u8 { Button, DPad, Pedal, Steering, Action, Stick };
        enum class Shape : u8 { Rect, Circle };
        Kind kind = Kind::Button;
        Shape shape = Shape::Circle;
        float x = 0, y = 0, w = 0, h = 0;
        // Placement key (TouchConfig::placements): controls sharing one move and resize
        // together. Empty for the steering zone, which follows the screen.
        const char* key = "";
        bool hidden = false; // hidden in the layout editor: not drawn, takes no touches
        bool no_slide = false; // takes only a finger put down on it, never one sliding onto it (reverse)
        bool keep_shown = false; // never fades (photo mode's SAVE): drawn and pressed while the rest is faded out
        PadButton button = PadButton::Cross; // Button / Pedal
        int extra = -1; // Button: one of the app's own controls (PadState::extra's bit) it holds instead of `button`
        TouchAction action = TouchAction::None; // Action
        std::string label;                   // short text; empty for face-button symbols
        bool active = false;                 // currently held
        bool off = false;                    // the ghost's and the line's: hidden now, drawn gray
        float value = 0.0f;                  // pedal pressure / steering -1..1
        // Steering: where the finger went down (knob origin), valid while active. Stick: its
        // knob (knob_x, knob_y; at its centre unless active).
        float origin_x = 0, origin_y = 0, knob_x = 0, knob_y = 0;
    };

    void configure(const TouchConfig& cfg);
    const TouchConfig& config() const { return cfg_; }
    void set_layout(TouchLayout layout);
    // Ours: the menu layout's top row (L1, R1, SELECT, START), shown by default. A page that never
    // reads those buttons leaves it out, so it keeps off the page's title and first rows.
    void set_menu_top_row(bool shown);
    // The whole window in UI units; extends past 0..kWidth / 0..kHeight where
    // the game area is letterboxed. Controls anchor to its edges, so they sit
    // in the side bars of wide phones. Default: the game area itself.
    void set_screen(float x0, float y0, float x1, float y1);
    // Size of the game area (UI units, from (0, 0)): 640x360, or another width with
    // Settings -> Display -> Aspect ratio. The screen is never smaller.
    void set_game_area(float w, float h);
    // Parts of the screen edges (UI units) that controls must stay clear of:
    // display cutouts and rounded corners. Controls keep at least their
    // normal margin from the screen edge, or this inset plus a little.
    void set_insets(float left, float top, float right, float bottom);
    // Part of the game area (set_game_area) not covered by visible
    // controls: HUD elements inside it stay clear of the thumbs. The full
    // area when the controls are hidden. The steering zone doesn't count.
    TouchRect safe_area() const;
    // The visible controls' drawn bounds (UI units), the steering zone left
    // out; empty while the controls are hidden.
    std::vector<TouchRect> control_bounds() const;
    // `r` (UI units) moved up until it is clear of every visible control's
    // touch area, so a button a screen draws there can still be tapped.
    // Unchanged while the controls are hidden. The steering zone doesn't count.
    TouchRect clear_above(TouchRect r) const;
    TouchLayout layout() const { return layout_; }
    // The whole screen as set by set_screen (UI units).
    TouchRect screen() const { return {screen_x0_, screen_y0_, screen_x1_ - screen_x0_, screen_y1_ - screen_y0_}; }

    // Layout editor. Keys are Widget::key; a group's bounds are its widgets' drawn bounds
    // (hidden ones too, visible or not). The key of the control at (x, y), hidden ones
    // included and the steering zone left out; empty when none.
    std::string_view key_at(float x, float y) const;
    TouchRect group_bounds(std::string_view key) const;
    // The placement that puts `key`'s centre at (x, y) (UI units as drawn), keeping its size
    // and kept on the screen (up to its very edges: past the margin and any cutout or
    // rounded-corner inset, which only the default layout keeps clear of).
    TouchPlacement placement_at(std::string_view key, float x, float y) const;

    // Finger input in UI coordinates. `pressure` is 0..1 as reported by the
    // touchscreen. Returns true when the finger landed on a control (the
    // caller should then not pass the touch on to the screen).
    bool finger_down(u64 id, float x, float y, float pressure);
    void finger_move(u64 id, float x, float y, float pressure);
    void finger_up(u64 id);
    void release_all();
    // True if (x, y) is on a control of the current layout, or would look around
    // (used to swallow the mouse events SDL synthesizes from touches).
    bool hit(float x, float y) const;
    // Ours: a finger put down at (x, y) looks around: the driving layout's open screen, at least
    // kLookClear from every visible control's touch area (with tilt steering the steering zone is
    // open screen). Dragging it sideways turns the view: kLookRange for 90 degrees,
    // twice that for behind; the race pad's right stick points that way while it is down
    // (CameraRig::set_look), and lifting it lets the view turn back ahead.
    bool opens_look(float x, float y) const;
    static constexpr float kLookClear = 20.0f;      // UI units
    static constexpr float kLookRange = 0.15f * 640; // UI units of drag for 90 degrees

    // Visibility in auto mode: a touch shows the controls, gamepad or
    // keyboard input hides them.
    void note_touch() { touch_active_ = true; }
    void note_other_input();
    bool visible() const;

    // Ours: while a race is only watched (replays, demonstrations; set every frame) the
    // controls fade out kFadeDelay seconds after the last touch and fade back in on the next
    // one. Once faded out a touch anywhere only brings them back: it presses nothing it
    // can't see, and the screen underneath never gets it. The controls keep their place in
    // safe_area() / control_bounds() meanwhile, so the HUD doesn't jump as they come and go.
    void set_fade(bool on);
    // How much of the controls is drawn, 0..1 (multiplies TouchConfig::opacity): 1 unless fading.
    float alpha() const { return alpha_; }
    bool faded_out() const { return fade_ && alpha_ <= 0.0f && visible(); }
    static constexpr double kFadeDelay = 3.0; // seconds after the last touch
    static constexpr double kFadeOut = 0.6, kFadeIn = 0.15; // seconds for a whole fade

    // `roll` is the device roll in radians (InputManager::tilt_roll): tilt_range
    // degrees of it is full lock with tilt steering.
    void update(double dt, float roll);
    // Contribution to player 1's pad; neutral when hidden.
    const PadState& pad() const { return pad_; }
    // An action control pressed down in the last update() (one frame per press).
    bool action_pressed(TouchAction a) const { return a != TouchAction::None && (pressed_actions_ & (1u << unsigned(a))) != 0; }
    // An action control held down (a finger on it).
    bool action_held(TouchAction a) const { return a != TouchAction::None && (held_actions_ & (1u << unsigned(a))) != 0; }
    const std::vector<Widget>& widgets() const { return widgets_; }
    // The Photo layout's gestures since the last call (then none again).
    TouchGesture take_gesture() { return std::exchange(gesture_, TouchGesture{}); }
    // The Photo layout's camera menu: shown or not, and its rows' values (kPhotoMenuActions' rows:
    // follow, shutter, aperture, aspect, orientation, grid).
    void set_photo_menu(bool shown, const std::vector<std::string>& values);
    bool photo_menu() const { return photo_menu_; }
    // Ours: a button of the driving layout for one of the app's own controls (input/extra_controls.h,
    // 0 .. 7): held, it holds that control on player 1's pad (PadState::extra) as a binding of it does.
    // It sits above shift down (placement key drive.extra), `label` on it. -1, the default: no such button.
    void set_extra_button(int control, std::string label);
    int extra_button() const { return extra_control_; }
    // Ours: the driving layout's buttons that show or hide the ghost and the racing line (TouchAction::Ghost,
    // Line; placement keys drive.ghost, drive.line), each there only while the run has one. They sit at the
    // screen's edge over the steering, the line's above the ghost's; one alone takes the upper place; gray while
    // what it switches is hidden. Neither by default.
    void set_switches(TouchSwitches s);
    TouchSwitches switches() const { return switches_; }

private:
    struct Finger {
        u64 id = 0;
        int widget = -1;
        float x = 0, y = 0, pressure = 1.0f;
        float origin_x = 0, origin_y = 0; // steering: touch-down point
        bool look = false;     // on the open screen: looks around (opens_look), no widget
        bool gesture = false;  // the Photo layout's open screen: drags and pinches (TouchGesture)
        bool seen = false;     // reported by at least one update()
        bool released = false; // lifted before any update() saw it: report once, then drop
    };

    // Edges the controls keep to, in the right-handed layout (before mirroring).
    struct Area {
        float L, R, T, B;     // the screen
        float mL, mR, mT, mB; // less the margin / cutout insets
        float mid;            // the screen's centre line
    };
    Area area() const;
    void build_layout();
    void rebuild_keeping_fingers(); // with other widgets: a finger keeps its own, one whose widget went is dropped
    void apply_placements(const Area& a);
    int widget_at(float x, float y, bool hidden = false) const;
    Finger* find(u64 id);
    float pedal_value(const Widget& w, const Finger& f) const;
    int dpad_direction(const Widget& w, float x, float y) const; // -1 none, else PadButton

    TouchConfig cfg_;
    float screen_x0_ = 0, screen_y0_ = 0, screen_x1_ = 640, screen_y1_ = 360;
    float game_w_ = 640, game_h_ = 360;
    float inset_l_ = 0, inset_t_ = 0, inset_r_ = 0, inset_b_ = 0;
    TouchLayout layout_ = TouchLayout::None;
    bool touch_active_ = false;
    bool fade_ = false;
    float alpha_ = 1.0f;
    double idle_ = 0; // seconds since the last touch (fading)
    std::vector<Widget> widgets_;
    std::vector<Finger> fingers_;
    PadState pad_;
    u32 held_actions_ = 0, pressed_actions_ = 0; // bit (1 << TouchAction)
    TouchGesture gesture_;
    bool photo_menu_ = false;
    std::vector<std::string> photo_values_;
    bool menu_top_row_ = true; // set_menu_top_row
    int extra_control_ = -1; // set_extra_button
    std::string extra_label_;
    TouchSwitches switches_; // set_switches
};

} // namespace gt3r
