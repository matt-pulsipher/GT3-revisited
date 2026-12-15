// The headset's settings ([vr], xr::Settings). Only VR builds have them (GT3R_XR): elsewhere
// this file compiles to nothing.

#include "test_framework.h"

#if GT3R_XR

#include "base/config.h"
#include "xr/xr_session.h"

#include <cmath>

using namespace gt3r;

// The seat side: center by default; left and right move the in-car seat seat_offset across the
// car (x right), and `car` to the side the driven car has its wheel on (the middle when unknown).
TEST(xr_settings_seat_side) {
    const xr::Settings d = xr::Settings::load(IniDocument::parse(""));
    CHECK(d.seat_side == xr::SeatSide::Center && std::fabs(d.seat_offset - 0.36f) < 1e-6f);
    CHECK(d.seat(-1).x == 0 && d.seat(1).x == 0 && d.seat(0).x == 0);

    struct Want {
        const char* text;
        xr::SeatSide side;
        float x_left_car, x_right_car; // across the car, in a left- and a right-hand-drive car
    };
    const Want wants[] = {
        {"center", xr::SeatSide::Center, 0, 0},      {"left", xr::SeatSide::Left, -0.4f, -0.4f},
        {"Right", xr::SeatSide::Right, 0.4f, 0.4f},  {"car", xr::SeatSide::Car, -0.4f, 0.4f},
        {"middle", xr::SeatSide::Center, 0, 0},
    };
    for (const Want& w : wants) {
        const std::string ini = std::string("[vr]\nseat_side = ") + w.text +
                                "\nseat_offset = 0.4\nseat_height = 0.1\nseat_forward = 0.2\n";
        const xr::Settings s = xr::Settings::load(IniDocument::parse(ini));
        CHECK(s.seat_side == w.side);
        CHECK(std::fabs(s.seat(-1).x - w.x_left_car) < 1e-6f && std::fabs(s.seat(1).x - w.x_right_car) < 1e-6f);
        CHECK(std::fabs(s.seat(0).x - (w.side == xr::SeatSide::Car ? 0.0f : w.x_left_car)) < 1e-6f); // (a car the disc has no word on)
        // Height up, reach forward (z is back), whatever the side.
        CHECK(std::fabs(s.seat(1).y - 0.1f) < 1e-6f && std::fabs(s.seat(1).z + 0.2f) < 1e-6f);
        // Saved and read back the same.
        IniDocument out;
        s.save(out);
        const xr::Settings back = xr::Settings::load(out);
        CHECK(back.seat_side == s.seat_side && std::fabs(back.seat_offset - s.seat_offset) < 1e-6f);
    }
    // The distance stays inside the car.
    CHECK(std::fabs(xr::Settings::load(IniDocument::parse("[vr]\nseat_offset = 3\n")).seat_offset - 0.6f) < 1e-6f);
    CHECK(std::fabs(xr::Settings::load(IniDocument::parse("[vr]\nseat_offset = 0\n")).seat_offset - 0.1f) < 1e-6f);
}

// The in-car views' body roll (issue 428): all of it by default, a share 0..100, kept by a save.
TEST(xr_settings_body_roll) {
    CHECK(xr::Settings::load(IniDocument::parse("")).body_roll == 1);
    CHECK(std::fabs(xr::Settings::load(IniDocument::parse("[vr]\nbody_roll = 40\n")).body_roll - 0.4f) < 1e-6f);
    CHECK(xr::Settings::load(IniDocument::parse("[vr]\nbody_roll = 300\n")).body_roll == 1);
    CHECK(xr::Settings::load(IniDocument::parse("[vr]\nbody_roll = -5\n")).body_roll == 0);
    CHECK(xr::Settings::load(IniDocument::parse("[vr]\nbody_roll = nan\n")).body_roll == 1);
    xr::Settings s;
    s.body_roll = 0.3f;
    IniDocument cfg;
    s.save(cfg);
    CHECK(cfg.get("vr", "body_roll") == "30" && std::fabs(xr::Settings::load(cfg).body_roll - 0.3f) < 1e-6f);
}

// The windows from inside (issue 320): clear by default, tinted on request, kept by a save.
TEST(xr_settings_car_windows) {
    CHECK(xr::Settings::load(IniDocument::parse("")).clear_windows);
    CHECK(!xr::Settings::load(IniDocument::parse("[vr]\ncar_windows = Tinted\n")).clear_windows);
    CHECK(xr::Settings::load(IniDocument::parse("[vr]\ncar_windows = clear\n")).clear_windows);
    for (bool clear : {false, true}) {
        xr::Settings s;
        s.clear_windows = clear;
        IniDocument cfg;
        s.save(cfg);
        CHECK(xr::Settings::load(cfg).clear_windows == clear);
    }
}

// The window's crop (window_crop, on by default): the head's forward direction at the window's
// center, the widest view about it of the window's shape that the eye's picture holds.
TEST(xr_settings_window_crop) {
    CHECK(xr::Settings::load(IniDocument::parse("")).window_crop);
    CHECK(!xr::Settings::load(IniDocument::parse("[vr]\nwindow_crop = off\n")).window_crop);
    xr::Settings s;
    s.window_crop = false;
    IniDocument out;
    s.save(out);
    CHECK(!xr::Settings::load(out).window_crop);

    // A left eye that sees 57 degrees to its left and 46.5 to its right, 50 up and down: the head
    // looks straight through it.
    xr::Eye eye;
    eye.width = 1000, eye.height = 1000;
    eye.tan_left = -std::tan(57 * 3.14159265f / 180), eye.tan_right = std::tan(46.5f * 3.14159265f / 180);
    eye.tan_down = -std::tan(50 * 3.14159265f / 180), eye.tan_up = std::tan(50 * 3.14159265f / 180);
    const xr::Pose ahead;
    const float tw = 1600, th = 900;
    const SDL_FRect r = xr::fit_eye_centered(eye, ahead, tw, th);
    // Ahead lies right of the picture's middle; it lands on the window's center.
    const float u = -eye.tan_left / (eye.tan_right - eye.tan_left);
    CHECK(u > 0.55f);
    CHECK(std::fabs(r.x + u * r.w - tw / 2) < 0.5f && std::fabs(r.y + 0.5f * r.h - th / 2) < 0.5f);
    // The nearer edge (the right) meets the window's right edge; nothing past the picture shows.
    CHECK(std::fabs(r.x + r.w - tw) < 0.5f && r.x <= 0 && r.y <= 0 && r.y + r.h >= th - 0.5f);
    // Uncropped (fit_picture, cover), the picture's middle is at the center.
    const SDL_FRect whole = xr::fit_picture(eye.width, eye.height, tw, th, true);
    CHECK(std::fabs(whole.x + whole.w / 2 - tw / 2) < 0.5f);

    // A screen angled 10 degrees outward (the eye turned left about y): ahead lies further right.
    xr::Eye canted = eye;
    canted.pose.qw = std::cos(5 * 3.14159265f / 180), canted.pose.qy = std::sin(5 * 3.14159265f / 180);
    const SDL_FRect c = xr::fit_eye_centered(canted, ahead, tw, th);
    const float tx = std::tan(10 * 3.14159265f / 180); // ahead, 10 degrees right of the eye's axis
    const float uc = (tx - eye.tan_left) / (eye.tan_right - eye.tan_left);
    CHECK(uc > u && std::fabs(c.x + uc * c.w - tw / 2) < 0.5f);

    // The head turned away from the picture: the whole picture, as without the crop.
    xr::Pose back;
    back.qw = 0, back.qy = 1;
    const SDL_FRect b = xr::fit_eye_centered(eye, back, tw, th);
    CHECK(b.x == whole.x && b.w == whole.w && b.y == whole.y && b.h == whole.h);
}

#endif // GT3R_XR
