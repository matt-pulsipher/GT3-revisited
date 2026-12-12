#include "input/touch_controls.h"

#include "base/config.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <cstdio>
#include <cstdlib>
#include <numbers>
#include <optional>
#include <utility>

namespace gt3r {

namespace {

// The 640x360 UI (Ui::kWidth/kHeight; src/app is not visible here): the steering range's and
// the steering zone's scale. The game area's own size is set_game_area's.
constexpr float kW = 640.0f;
constexpr float kH = 360.0f;
constexpr float kMargin = 14.0f;
constexpr float kGap = 10.0f;
constexpr float kHitScale = 1.2f; // circles take touches out to 1.2 x their radius: fingers are bigger

float parse_float(const std::optional<std::string>& s, float def, float lo, float hi) {
    if (!s) return def;
    char* end = nullptr;
    float v = std::strtof(s->c_str(), &end);
    if (end == s->c_str()) return def;
    return std::clamp(v, lo, hi);
}

std::string format_float(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return buf;
}

// Placement keys (TouchConfig::placements) of each layout's controls, in config.ini order.
constexpr const char* kDriveKeys[] = {"drive.gas",     "drive.brake", "drive.up",     "drive.down",  "drive.handbrake",
                                      "drive.reverse", "drive.pause", "drive.camera", "drive.steer", "drive.music",
                                      "drive.extra",   "drive.ghost", "drive.line",   "drive.look"};
constexpr const char* kMenuKeys[] = {"menu.dpad", "menu.buttons", "menu.l1", "menu.r1", "menu.select", "menu.start"};

std::string_view layout_prefix(TouchLayout layout) {
    return layout == TouchLayout::Driving ? "drive."
           : layout == TouchLayout::Menu  ? "menu."
           : layout == TouchLayout::Photo ? "photo."
                                          : "";
}

std::string format_units(float v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), v == std::round(v) ? "%.0f" : "%.1f", v);
    return buf;
}

// `c` moved so that [c - half, c + half] lies within [lo, hi]; centred when it can't fit.
float fit(float c, float half, float lo, float hi) {
    if (hi - lo < 2 * half) return (lo + hi) / 2;
    return std::clamp(c, lo + half, hi - half);
}

// A widget's drawn bounds (circles: centre and radius).
TouchRect drawn_bounds(const TouchControls::Widget& w) {
    if (w.shape == TouchControls::Widget::Shape::Circle) return {w.x - w.w, w.y - w.h, 2 * w.w, 2 * w.h};
    return {w.x, w.y, w.w, w.h};
}

TouchRect unite(const TouchRect& a, const TouchRect& b) {
    if (a.w <= 0 && a.h <= 0) return b;
    const float x0 = std::min(a.x, b.x), y0 = std::min(a.y, b.y);
    const float x1 = std::max(a.x + a.w, b.x + b.w), y1 = std::max(a.y + a.h, b.y + b.h);
    return {x0, y0, x1 - x0, y1 - y0};
}

void press(PadState& pad, PadButton b, float v) {
    size_t i = static_cast<size_t>(b);
    pad.buttons = u16(pad.buttons | (1u << i));
    u8 p = is_pressure_sensitive(b) ? u8(std::clamp(std::lround(v * 255.0f), 1L, 255L)) : u8(255);
    pad.pressure[i] = std::max(pad.pressure[i], p);
}

} // namespace

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------

TouchPlacement TouchPlacement::parse(std::string_view s) {
    std::vector<std::string> tokens;
    std::string cur;
    for (char ch : s) {
        if (ch == ' ' || ch == '\t' || ch == ',') {
            if (!cur.empty()) tokens.push_back(to_lower(cur)), cur.clear();
        } else {
            cur += ch;
        }
    }
    if (!cur.empty()) tokens.push_back(to_lower(cur));
    auto number = [&](size_t i, float& out) {
        if (i >= tokens.size()) return false;
        char* end = nullptr;
        float v = std::strtof(tokens[i].c_str(), &end);
        if (end == tokens[i].c_str() || !std::isfinite(v)) return false;
        out = std::clamp(v, -4000.0f, 4000.0f);
        return true;
    };
    TouchPlacement p;
    bool have_y = false;
    for (size_t i = 0; i < tokens.size(); ++i) {
        const std::string& t = tokens[i];
        float v = 0;
        if ((t == "left" || t == "center" || t == "centre" || t == "right") && number(i + 1, v)) {
            p.ax = t == "left" ? AnchorX::Left : t == "right" ? AnchorX::Right : AnchorX::Centre;
            p.x = v, ++i;
        } else if ((t == "top" || t == "bottom") && number(i + 1, v)) {
            p.ay = t == "top" ? AnchorY::Top : AnchorY::Bottom;
            p.y = v, have_y = true, ++i;
        } else if (t == "size" && number(i + 1, v)) {
            p.scale = std::clamp(v, kMinScale, kMaxScale), ++i;
        } else if (t == "hidden") {
            p.hidden = true;
        } else if (t == "shown") {
            p.shown = true;
        }
    }
    if (!have_y) p.ax = AnchorX::Default; // half a position: the default one
    if (!p.moved()) p.ay = AnchorY::Bottom, p.x = p.y = 0;
    return p;
}

std::string TouchPlacement::to_string() const {
    std::string out;
    auto part = [&](const std::string& s) { out += (out.empty() ? "" : " ") + s; };
    if (moved()) {
        part(ax == AnchorX::Left ? "left" : ax == AnchorX::Right ? "right" : "center");
        part(format_units(x));
        part(ay == AnchorY::Top ? "top" : "bottom");
        part(format_units(y));
    }
    if (scale != 1.0f) part("size " + format_float(scale));
    if (hidden) part("hidden");
    else if (shown) part("shown");
    return out;
}

TouchPlacement TouchConfig::placement(std::string_view key) const {
    auto it = placements.find(key);
    return it == placements.end() ? TouchPlacement{} : it->second;
}

void TouchConfig::set_placement(std::string_view key, const TouchPlacement& p) {
    if (p.is_default()) {
        if (auto it = placements.find(key); it != placements.end()) placements.erase(it);
    } else {
        placements.insert_or_assign(std::string(key), p);
    }
}

bool TouchConfig::default_hidden(std::string_view key) const { return key == "drive.music"; }

bool TouchConfig::hidden(std::string_view key) const {
    const TouchPlacement p = placement(key);
    return p.hidden || (default_hidden(key) && !p.shown);
}

void TouchConfig::reset_placements(TouchLayout layout) {
    const std::string_view prefix = layout_prefix(layout);
    if (!prefix.empty()) std::erase_if(placements, [&](const auto& e) { return e.first.starts_with(prefix); });
}

bool TouchConfig::customized(TouchLayout layout) const {
    const std::string_view prefix = layout_prefix(layout);
    if (prefix.empty()) return false;
    for (const auto& e : placements)
        if (e.first.starts_with(prefix)) return true;
    return false;
}

TouchConfig TouchConfig::load(const IniDocument& ini) {
    TouchConfig c;
    auto get = [&](const char* key) { return ini.get("touch", key); };
    if (auto v = get("mode")) {
        std::string m = to_lower(*v);
        c.mode = m == "on" || m == "1" ? Mode::On : m == "off" || m == "0" ? Mode::Off : Mode::Auto;
    }
    if (auto v = get("steering")) {
        std::string m = to_lower(*v);
        c.steering = m == "tilt" ? Steering::Tilt : m == "buttons" ? Steering::Buttons : Steering::Drag;
    }
    if (auto v = get("pedals")) {
        std::string m = to_lower(*v);
        c.pedals = m == "area" ? Pedals::Area : m == "full" ? Pedals::Full : Pedals::Position;
    }
    c.pedal_min = parse_float(get("pedal_min"), c.pedal_min, 0.0f, 1.0f);
    c.steer_range = parse_float(get("steer_range"), c.steer_range, 0.03f, 0.5f);
    if (auto v = get("look")) c.look = to_lower(*v) != "off" && *v != "0";
    c.tilt_range = parse_float(get("tilt_range"), c.tilt_range, 10.0f, 90.0f);
    c.tilt_deadzone = parse_float(get("tilt_deadzone"), c.tilt_deadzone, 0.0f, 0.5f);
    c.opacity = parse_float(get("opacity"), c.opacity, 0.05f, 1.0f);
    c.size = parse_float(get("size"), c.size, 0.6f, 1.6f);
    if (auto v = get("left_handed")) c.left_handed = to_lower(*v) == "on" || *v == "1";
    auto load_keys = [&](const auto& keys) {
        for (const char* k : keys)
            if (auto v = get(k)) c.set_placement(k, TouchPlacement::parse(*v));
    };
    load_keys(kDriveKeys);
    load_keys(kMenuKeys);
    return c;
}

void TouchConfig::save(IniDocument& ini) const {
    ini.set("touch", "mode", mode == Mode::On ? "on" : mode == Mode::Off ? "off" : "auto");
    ini.set("touch", "steering", steering == Steering::Tilt ? "tilt" : steering == Steering::Buttons ? "buttons" : "drag");
    ini.set("touch", "pedals", pedals == Pedals::Area ? "area" : pedals == Pedals::Full ? "full" : "position");
    ini.set("touch", "pedal_min", format_float(pedal_min));
    ini.set("touch", "steer_range", format_float(steer_range));
    ini.set("touch", "look", look ? "drag" : "off");
    ini.set("touch", "tilt_range", format_float(tilt_range));
    ini.set("touch", "tilt_deadzone", format_float(tilt_deadzone));
    ini.set("touch", "opacity", format_float(opacity));
    ini.set("touch", "size", format_float(size));
    ini.set("touch", "left_handed", left_handed ? "on" : "off");
    auto save_keys = [&](const auto& keys) {
        for (const char* k : keys) {
            if (auto it = placements.find(k); it != placements.end()) ini.set("touch", k, it->second.to_string());
            else ini.remove("touch", k);
        }
    };
    save_keys(kDriveKeys);
    save_keys(kMenuKeys);
}

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------

void TouchControls::configure(const TouchConfig& cfg) {
    cfg_ = cfg;
    release_all();
    build_layout();
}

void TouchControls::set_photo_menu(bool shown, const std::vector<std::string>& values) {
    if (shown == photo_menu_ && values == photo_values_) return;
    photo_menu_ = shown, photo_values_ = values;
    if (layout_ != TouchLayout::Photo) return;
    // The widgets again (the rows and MENU's label); the menu's are last, so a finger on another
    // keeps its widget (one on a row that went keeps none).
    build_layout();
    std::erase_if(fingers_, [&](const Finger& f) { return f.widget >= int(widgets_.size()); });
}

void TouchControls::set_extra_button(int control, std::string label) {
    if (control < 0 || control > 7) control = -1, label.clear();
    if (control == extra_control_ && label == extra_label_) return;
    extra_control_ = control, extra_label_ = std::move(label);
    if (layout_ == TouchLayout::Driving) rebuild_keeping_fingers();
}

void TouchControls::set_switches(TouchSwitches s) {
    if (s == switches_) return;
    switches_ = s;
    if (layout_ == TouchLayout::Driving) rebuild_keeping_fingers();
}

void TouchControls::rebuild_keeping_fingers() {
    const std::vector<Widget> before = std::move(widgets_);
    build_layout();
    std::erase_if(fingers_, [&](Finger& f) {
        if (f.widget < 0) return false; // (looking around)
        const Widget& was = before[size_t(f.widget)];
        const auto same = std::find_if(widgets_.begin(), widgets_.end(), [&](const Widget& w) {
            return std::string_view(w.key) == was.key && w.kind == was.kind && w.button == was.button && w.action == was.action;
        });
        f.widget = int(same - widgets_.begin());
        return same == widgets_.end();
    });
}

void TouchControls::set_menu_top_row(bool shown) {
    if (shown == menu_top_row_) return;
    menu_top_row_ = shown;
    if (layout_ != TouchLayout::Menu) return;
    release_all();
    build_layout();
}

void TouchControls::set_layout(TouchLayout layout) {
    if (layout == layout_) return;
    layout_ = layout;
    release_all(); // never carry a held control into another context
    build_layout();
}

TouchControls::Area TouchControls::area() const {
    // Anchor to the whole screen, not just the 16:9 game area, so wide phones
    // get the controls in the side bars and tablets in the top/bottom bars.
    Area a;
    a.L = screen_x0_, a.R = screen_x1_, a.T = screen_y0_, a.B = screen_y1_, a.mid = (a.L + a.R) / 2;
    // Edges of the area the controls sit in: kMargin from the screen edge, or
    // clear of a cutout / rounded corner inset.
    // The layout is built right-handed and mirrored afterwards, so mirrored
    // layouts swap the left and right insets.
    const bool mirror = cfg_.left_handed;
    const float il = mirror ? inset_r_ : inset_l_, ir = mirror ? inset_l_ : inset_r_;
    a.mL = a.L + std::max(kMargin, il + 4), a.mR = a.R - std::max(kMargin, ir + 4);
    a.mT = a.T + std::max(kMargin, inset_t_ + 4), a.mB = a.B - std::max(kMargin, inset_b_ + 4);
    return a;
}

void TouchControls::build_layout() {
    widgets_.clear();
    const float s = cfg_.size;
    const Area A = area();
    const float L = A.L, B = A.B, cx_mid = A.mid;
    const float mL = A.mL, mR = A.mR, mT = A.mT, mB = A.mB;
    auto add = [&](Widget w, const char* key) {
        w.key = key;
        widgets_.push_back(std::move(w));
    };
    auto button = [&](float cx, float cy, float r, PadButton b, std::string label) {
        Widget w;
        w.kind = Widget::Kind::Button;
        w.shape = Widget::Shape::Circle;
        w.x = cx, w.y = cy, w.w = r, w.h = r;
        w.button = b;
        w.label = std::move(label);
        return w;
    };
    auto rect_button = [&](float x, float y, float w_, float h, PadButton b, std::string label) {
        Widget w = button(0, 0, 0, b, std::move(label));
        w.shape = Widget::Shape::Rect;
        w.x = x, w.y = y, w.w = w_, w.h = h;
        return w;
    };

    if (layout_ == TouchLayout::Driving) {
        if (cfg_.steering == TouchConfig::Steering::Buttons) {
            // Left / Right press the race pad's d-pad, which the race reads as GT3 does a DualShock 2's: full lock,
            // turned in at GT3's digital rate (race/controls.h, physics §4.4).
            const float bw = 84 * s, bh = 96 * s;
            add(rect_button(mL, mB - bh, bw, bh, PadButton::Left, ""), "drive.steer");
            add(rect_button(mL + bw + kGap, mB - bh, bw, bh, PadButton::Right, ""), "drive.steer");
        } else {
            // Steering zone first: everything after it takes priority in widget_at.
            Widget steer;
            steer.kind = Widget::Kind::Steering;
            steer.shape = Widget::Shape::Rect;
            steer.x = L, steer.y = kH * 0.22f, steer.w = cx_mid - L, steer.h = B - steer.y;
            add(steer, "");
        }

        const float pw = 62 * s, ph = 132 * s;
        Widget gas;
        gas.kind = Widget::Kind::Pedal;
        gas.shape = Widget::Shape::Rect;
        gas.x = mR - pw, gas.y = mB - ph, gas.w = pw, gas.h = ph;
        gas.button = PadButton::Cross;
        gas.label = "GAS";
        Widget brake = gas;
        brake.x = gas.x - kGap - pw;
        brake.button = PadButton::Square;
        brake.label = "BRAKE";
        add(gas, "drive.gas");
        add(brake, "drive.brake");

        const float r = 22 * s, up_y = gas.y - kGap - r;
        // The race pad's buttons in GT3's meaning (race/controls.h), whatever the race layout.
        add(button(gas.x + pw / 2, up_y, r, PadButton::R2, "UP"), "drive.up");
        add(button(brake.x + pw / 2, brake.y - kGap - r, r, PadButton::L2, "DOWN"), "drive.down");
        const float hb = 18 * s;
        add(button(brake.x - kGap - hb, mB - hb, hb, PadButton::Circle, "HB"), "drive.handbrake");
        // GT3's reverse (Triangle, held), above shift up: out of the way of the thumb on the pedals
        // (on 20:9 phones in the side bar, clear of the HUD), its touch area apart from shift up's.
        // Where the screen is too short for that (large controls), above the handbrake instead. A
        // finger sliding onto it never reverses (finger_move): only a touch put down on it.
        const float apart = (r + hb) * kHitScale + kGap / 2;
        float rev_x = gas.x + pw / 2, rev_y = up_y - apart;
        if (rev_y - hb < mT) rev_x = brake.x - kGap - hb, rev_y = mB - hb - (2 * hb * kHitScale + kGap / 2);
        Widget rev = button(rev_x, rev_y, hb, PadButton::Triangle, "REV");
        rev.no_slide = true;
        add(rev, "drive.reverse");

        // The top row: pause in the middle, the camera and look back right of it, the song buttons left of it. Each
        // button's touch area is a full gap clear of its neighbor's, so a tap at the camera's or a song
        // button's near edge never pauses the race.
        const float sr = 15 * s, step = 2 * sr * kHitScale + kGap;
        add(button(cx_mid, mT + sr, sr, PadButton::Start, "||"), "drive.pause");
        add(button(cx_mid + step, mT + sr, sr, PadButton::R1, "CAM"), "drive.camera");
        // Ours: the song buttons, left of the pause button as the camera is right of it.
        for (TouchAction act : {TouchAction::PreviousSong, TouchAction::NextSong}) {
            Widget w = button(cx_mid - (act == TouchAction::PreviousSong ? 2 : 1) * step, mT + sr, sr,
                              PadButton::Start, "");
            w.kind = Widget::Kind::Action;
            w.action = act;
            add(w, "drive.music");
        }
        // Ours: look back (L1, held: the race pad's, race/controls.h look_back_held) right of the camera, or where its touch
        // area would meet shift down's (the largest control sizes), left of the song buttons' places.
        {
            float look_x = cx_mid + 2 * step;
            const float hr = sr * kHitScale;
            for (const Widget& o : widgets_)
                if (o.shape == Widget::Shape::Circle && o.kind != Widget::Kind::Steering &&
                    std::hypot(o.x - look_x, o.y - (mT + sr)) <= hr + o.w * kHitScale + kGap / 2)
                    look_x = cx_mid - 3 * step;
            add(button(look_x, mT + sr, sr, PadButton::L1, "REAR"), "drive.look");
        }
        // Ours: the app's extra button (set_extra_button): above shift down as reverse is above shift up, else left
        // of shift down, else beside the brake pedal: the first of those whose touch area is clear of every
        // other control's (the screen too short or the controls too large for the ones before).
        if (extra_control_ >= 0) {
            const float down_y = brake.y - kGap - r, gap = 2 * r * kHitScale + kGap / 2, hr = r * kHitScale;
            const auto clear = [&](float x, float y) {
                if (y - hr < mT || y + hr > mB || x - hr < mL) return false;
                for (const Widget& o : widgets_) {
                    if (o.kind == Widget::Kind::Steering) continue;
                    if (o.shape == Widget::Shape::Circle) {
                        if (std::hypot(o.x - x, o.y - y) <= hr + o.w * kHitScale + kGap / 4) return false;
                    } else if (x + hr > o.x && x - hr < o.x + o.w && y + hr > o.y && y - hr < o.y + o.h) {
                        return false;
                    }
                }
                return true;
            };
            const float side_x = brake.x - kGap / 2 - hr;
            const std::pair<float, float> spots[] = {{brake.x + pw / 2, down_y - gap},
                                                     {brake.x + pw / 2 - gap, down_y},
                                                     {side_x, brake.y + hr},
                                                     {side_x, brake.y + ph / 2},
                                                     {side_x - gap, brake.y + hr}};
            auto [ex, ey] = spots[0];
            bool found = false;
            for (const auto& [x, y] : spots)
                if (!found && clear(x, y)) ex = x, ey = y, found = true;
            // Else the nearest clear place leftward of the brake pedal, bottom up; none: above shift down, on the screen.
            for (float x = side_x; !found && x > cx_mid; x -= kGap)
                for (float y = mB - hr; !found && y > mT + hr; y -= kGap)
                    if (clear(x, y)) ex = x, ey = y, found = true;
            if (!found) ey = std::max(ey, mT + r);
            Widget w = button(ex, ey, r, PadButton::Start, extra_label_);
            w.extra = extra_control_;
            add(w, "drive.extra");
        }
        // Ours: the racing line's and the ghost's buttons (set_switches) at the edge over the steering, one under the
        // other, the first a little under the race display's corner, or higher where the steering buttons are too
        // large for two under that. One alone takes the first place.
        const float br = 20 * s, below = 2 * br * kHitScale + kGap / 2;
        const float lowest = mB - 96 * s - br * kHitScale - below; // (two of them over the steering buttons)
        float sw_y = std::max(mT + br, std::min(mT + 56, lowest));
        const auto add_switch = [&](TouchAction act, const char* key, bool off) {
            Widget w = button(mL + br, sw_y, br, PadButton::Start, "");
            w.kind = Widget::Kind::Action;
            w.action = act;
            w.off = off;
            add(w, key);
            sw_y += below;
        };
        if (switches_.line) add_switch(TouchAction::Line, "drive.line", switches_.line_off);
        if (switches_.ghost) add_switch(TouchAction::Ghost, "drive.ghost", switches_.ghost_off);
    } else if (layout_ == TouchLayout::Photo) {
        // The left stick where the menus' D-pad sits, UP / DOWN where the driving layout's shift
        // buttons do (the right thumb), SAVE and BACK along the top.
        const float sr = 56 * s;
        Widget stick;
        stick.kind = Widget::Kind::Stick;
        stick.shape = Widget::Shape::Circle;
        stick.x = stick.knob_x = mL + sr, stick.y = stick.knob_y = mB - sr, stick.w = stick.h = sr;
        add(stick, "photo.stick");
        const float r = 24 * s;
        add(button(mR - r, mB - r, r, PadButton::L2, "DOWN"), "photo.down");
        add(button(mR - r, mB - 3 * r - kGap, r, PadButton::R2, "UP"), "photo.up");
        auto action = [&](Widget w, TouchAction act) {
            w.kind = Widget::Kind::Action;
            w.action = act;
            return w;
        };
        // The roll beside the height: left of DOWN and of UP, as the thumb reaches them.
        const float rx = mR - 3 * r - kGap;
        add(action(button(rx, mB - r, r, PadButton::Start, "ROLL L"), TouchAction::RollLeft), "photo.roll");
        add(action(button(rx, mB - 3 * r - kGap, r, PadButton::Start, "ROLL R"), TouchAction::RollRight), "photo.roll");
        const float bw = 48 * s, bh = 20 * s;
        add(rect_button(mL, mT, bw, bh, PadButton::Circle, "BACK"), "photo.back");
        Widget save = rect_button(mR - bw, mT, bw, bh, PadButton::Cross, "SAVE");
        save.keep_shown = true; // (shown over the finished photo, when the rest has faded)
        add(save, "photo.save");
        add(action(rect_button(cx_mid - bw / 2, mT, bw, bh, PadButton::Start, photo_menu_ ? "MENU -" : "MENU +"),
                   TouchAction::PhotoMenu),
            "photo.menu");
        // The crosshair (the screen draws it): a tap focuses there.
        add(action(button(game_w_ / 2, game_h_ / 2, 20 * s, PadButton::Start, ""), TouchAction::Focus), "photo.focus");
        if (photo_menu_) { // the camera menu's rows under MENU: < value >
            const float aw = 26 * s, vw = 112 * s, rh = 16 * s, x0 = cx_mid - aw - kGap / 2 - vw / 2;
            const int rows = std::min(int(photo_values_.size()), int(std::size(kPhotoMenuActions)));
            for (int i = 0; i < rows; ++i) {
                const float y = mT + bh + kGap / 2 + float(i) * (rh + kGap / 3);
                const TouchAction* acts = kPhotoMenuActions[i];
                add(action(rect_button(x0, y, aw, rh, PadButton::Start, "<"), acts[0]), "photo.menu");
                add(action(rect_button(x0 + aw + kGap / 4, y, vw, rh, PadButton::Start, photo_values_[size_t(i)]), acts[1]),
                    "photo.menu");
                add(action(rect_button(x0 + aw + vw + kGap / 2, y, aw, rh, PadButton::Start, ">"), acts[1]), "photo.menu");
            }
        }
    } else if (layout_ == TouchLayout::Menu) {
        const float half = 54 * s;
        Widget pad;
        pad.kind = Widget::Kind::DPad;
        pad.shape = Widget::Shape::Rect;
        pad.x = mL, pad.y = mB - 2 * half, pad.w = 2 * half, pad.h = 2 * half;
        add(pad, "menu.dpad");

        const float r = 19 * s, off = 34 * s;
        const float cx = mR - half, cy = mB - half;
        add(button(cx, cy + off, r, PadButton::Cross, ""), "menu.buttons");
        add(button(cx + off, cy, r, PadButton::Circle, ""), "menu.buttons");
        add(button(cx - off, cy, r, PadButton::Square, ""), "menu.buttons");
        add(button(cx, cy - off, r, PadButton::Triangle, ""), "menu.buttons");

        const float bw = 40 * s, bh = 20 * s;
        if (menu_top_row_) {
            add(rect_button(mL, mT, bw, bh, PadButton::L1, "L1"), "menu.l1");
            add(rect_button(mR - bw, mT, bw, bh, PadButton::R1, "R1"), "menu.r1");
            add(rect_button(cx_mid - bw - 4, mT, bw, bh, PadButton::Select, "SEL"), "menu.select");
            add(rect_button(cx_mid + 4, mT, bw, bh, PadButton::Start, "START"), "menu.start");
        }
    }
    apply_placements(A);
    for (Widget& w : widgets_)
        if (*w.key) w.hidden = cfg_.hidden(w.key);
    if (cfg_.left_handed) {
        for (Widget& w : widgets_) w.x = w.shape == Widget::Shape::Circle ? A.L + A.R - w.x : A.L + A.R - w.x - w.w;
        // The steering buttons trade places, so Left stays on the left.
        Widget* left = nullptr;
        Widget* right = nullptr;
        for (Widget& w : widgets_)
            if (std::string_view(w.key) == "drive.steer") (w.button == PadButton::Left ? left : right) = &w;
        if (left && right) std::swap(left->x, right->x);
        Widget* prev = nullptr;
        Widget* next = nullptr;
        for (Widget& w : widgets_)
            if (w.action == TouchAction::PreviousSong || w.action == TouchAction::NextSong)
                (w.action == TouchAction::PreviousSong ? prev : next) = &w;
        if (prev && next) std::swap(prev->x, next->x);
    }
}

void TouchControls::apply_placements(const Area& a) {
    for (size_t i = 0; i < widgets_.size(); ++i) {
        const std::string_view key = widgets_[i].key;
        if (key.empty()) continue;
        bool first = true; // each group once, at its first widget
        for (size_t j = 0; j < i && first; ++j) first = key != widgets_[j].key;
        auto it = cfg_.placements.find(key);
        if (!first || it == cfg_.placements.end()) continue;
        const TouchPlacement& p = it->second;
        TouchRect b;
        for (size_t j = i; j < widgets_.size(); ++j)
            if (key == widgets_[j].key) b = unite(b, drawn_bounds(widgets_[j]));
        const float gx = b.x + b.w / 2, gy = b.y + b.h / 2, k = p.scale;
        float nx = gx, ny = gy;
        if (p.moved()) {
            using AX = TouchPlacement::AnchorX;
            nx = p.ax == AX::Left ? a.mL + p.x : p.ax == AX::Right ? a.mR - p.x : a.mid + p.x;
            ny = p.ay == TouchPlacement::AnchorY::Top ? a.mT + p.y : a.mB - p.y;
        }
        // Never off the screen, wherever its shape puts it. A control the player moved may go
        // right up to the screen's edges (past the margin, beside a punch-hole camera, into a
        // rounded corner); one left in place keeps the area the layout keeps to.
        if (p.moved()) nx = fit(nx, b.w * k / 2, a.L, a.R), ny = fit(ny, b.h * k / 2, a.T, a.B);
        else nx = fit(nx, b.w * k / 2, a.mL, a.mR), ny = fit(ny, b.h * k / 2, a.mT, a.mB);
        for (size_t j = i; j < widgets_.size(); ++j) {
            Widget& w = widgets_[j];
            if (key != w.key) continue;
            const bool round = w.shape == Widget::Shape::Circle;
            const float cx = round ? w.x : w.x + w.w / 2, cy = round ? w.y : w.y + w.h / 2;
            const float ncx = nx + (cx - gx) * k, ncy = ny + (cy - gy) * k;
            w.w *= k, w.h *= k;
            w.x = round ? ncx : ncx - w.w / 2, w.y = round ? ncy : ncy - w.h / 2;
        }
    }
}

std::string_view TouchControls::key_at(float x, float y) const {
    const int i = widget_at(x, y, true);
    return i < 0 ? std::string_view{} : std::string_view(widgets_[size_t(i)].key);
}

TouchRect TouchControls::group_bounds(std::string_view key) const {
    TouchRect b;
    if (key.empty()) return b;
    for (const Widget& w : widgets_)
        if (key == w.key) b = unite(b, drawn_bounds(w));
    return b;
}

TouchPlacement TouchControls::placement_at(std::string_view key, float x, float y) const {
    TouchPlacement p = cfg_.placement(key);
    const TouchRect b = group_bounds(key);
    if (b.w <= 0 || b.h <= 0) return p;
    const Area a = area();
    if (cfg_.left_handed) x = a.L + a.R - x; // placements are right-handed
    x = fit(x, b.w / 2, a.L, a.R), y = fit(y, b.h / 2, a.T, a.B);
    // Measured from the nearest edge (or the centre line), so the control keeps its
    // distance from the thumbs on screens of other shapes.
    using AX = TouchPlacement::AnchorX;
    const float third = (a.mR - a.mL) / 3;
    if (x < a.mL + third) p.ax = AX::Left, p.x = x - a.mL;
    else if (x > a.mR - third) p.ax = AX::Right, p.x = a.mR - x;
    else p.ax = AX::Centre, p.x = x - a.mid;
    if (y < (a.mT + a.mB) / 2) p.ay = TouchPlacement::AnchorY::Top, p.y = y - a.mT;
    else p.ay = TouchPlacement::AnchorY::Bottom, p.y = a.mB - y;
    p.x = std::round(p.x), p.y = std::round(p.y);
    return p;
}

void TouchControls::set_game_area(float w, float h) {
    if (!(w > 0) || !(h > 0) || (w == game_w_ && h == game_h_)) return;
    game_w_ = w, game_h_ = h;
    set_screen(screen_x0_, screen_y0_, screen_x1_, screen_y1_);
}

void TouchControls::set_screen(float x0, float y0, float x1, float y1) {
    // Never smaller than the game area; ignore sub-unit jitter.
    x0 = std::min(x0, 0.0f), y0 = std::min(y0, 0.0f), x1 = std::max(x1, game_w_), y1 = std::max(y1, game_h_);
    if (std::fabs(x0 - screen_x0_) < 0.5f && std::fabs(y0 - screen_y0_) < 0.5f && std::fabs(x1 - screen_x1_) < 0.5f &&
        std::fabs(y1 - screen_y1_) < 0.5f)
        return;
    screen_x0_ = x0, screen_y0_ = y0, screen_x1_ = x1, screen_y1_ = y1;
    // Same widgets in the same order, so held fingers stay valid.
    build_layout();
}

void TouchControls::set_insets(float left, float top, float right, float bottom) {
    left = std::max(left, 0.0f), top = std::max(top, 0.0f), right = std::max(right, 0.0f), bottom = std::max(bottom, 0.0f);
    if (std::fabs(left - inset_l_) < 0.5f && std::fabs(top - inset_t_) < 0.5f && std::fabs(right - inset_r_) < 0.5f &&
        std::fabs(bottom - inset_b_) < 0.5f)
        return;
    inset_l_ = left, inset_t_ = top, inset_r_ = right, inset_b_ = bottom;
    build_layout(); // same widgets in the same order: held fingers stay valid
}

std::vector<TouchRect> TouchControls::control_bounds() const {
    std::vector<TouchRect> out;
    if (!visible()) return out;
    for (const Widget& w : widgets_)
        if (w.kind != Widget::Kind::Steering && !w.hidden) out.push_back(drawn_bounds(w)); // the zone is only a hint
    return out;
}

TouchRect TouchControls::safe_area() const {
    const float W = game_w_, H = game_h_;
    TouchRect full{0, 0, W, H};
    if (!visible()) return full;
    float left = 0, right = W, top = 0;
    for (const Widget& w : widgets_) {
        if (w.kind == Widget::Kind::Steering || w.hidden) continue;
        const TouchRect b = drawn_bounds(w);
        // The ghost's and the line's buttons under the top corners: what is drawn there keeps clear of them by
        // control_bounds, and they take nothing from the rest of the area.
        if ((w.action == TouchAction::Ghost || w.action == TouchAction::Line) && b.y + b.h / 2 < H / 2) continue;
        float x0 = b.x, x1 = b.x + b.w, y0 = b.y, y1 = b.y + b.h;
        float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
        if (cy < H * 0.25f) top = std::max(top, y1);
        else if (cx < W / 2) left = std::max(left, x1);
        else right = std::min(right, x0);
    }
    left = std::clamp(left, 0.0f, W / 2), right = std::clamp(right, W / 2, W), top = std::clamp(top, 0.0f, H / 2);
    return {left, top, right - left, H - top};
}

TouchRect TouchControls::clear_above(TouchRect r) const {
    if (!visible()) return r;
    // Each move goes up, so once above a control `r` stays above it.
    for (bool moved = true; moved;) {
        moved = false;
        for (const Widget& w : widgets_) {
            if (w.kind == Widget::Kind::Steering || w.hidden) continue;
            const bool round = w.shape == Widget::Shape::Circle;
            const float hr = w.w * kHitScale;
            const float x0 = round ? w.x - hr : w.x, x1 = round ? w.x + hr : w.x + w.w;
            const float y0 = round ? w.y - hr : w.y, y1 = round ? w.y + hr : w.y + w.h;
            if (r.x < x1 && x0 < r.x + r.w && r.y < y1 && y0 < r.y + r.h) {
                r.y = y0 - kGap - r.h;
                moved = true;
            }
        }
    }
    return r;
}

int TouchControls::widget_at(float x, float y, bool hidden) const {
    for (int i = int(widgets_.size()) - 1; i >= 0; --i) {
        const Widget& w = widgets_[size_t(i)];
        if (w.hidden && !hidden) continue;
        if (w.shape == Widget::Shape::Circle) {
            float r = w.w * kHitScale;
            float dx = x - w.x, dy = y - w.y;
            if (dx * dx + dy * dy <= r * r) return i;
        } else if (x >= w.x && x < w.x + w.w && y >= w.y && y < w.y + w.h) {
            return i;
        }
    }
    return -1;
}

bool TouchControls::hit(float x, float y) const {
    return faded_out() || (visible() && (widget_at(x, y) >= 0 || opens_look(x, y) || layout_ == TouchLayout::Photo));
}

bool TouchControls::opens_look(float x, float y) const {
    if (layout_ != TouchLayout::Driving || !cfg_.look) return false;
    for (const Widget& w : widgets_) {
        if (w.hidden) continue;
        if (w.kind == Widget::Kind::Steering && cfg_.steering != TouchConfig::Steering::Drag) continue; // only a hint
        if (w.shape == Widget::Shape::Circle) {
            const float r = w.w * kHitScale + kLookClear, dx = x - w.x, dy = y - w.y;
            if (dx * dx + dy * dy <= r * r) return false;
        } else if (x >= w.x - kLookClear && x < w.x + w.w + kLookClear && y >= w.y - kLookClear &&
                   y < w.y + w.h + kLookClear) {
            return false;
        }
    }
    return true;
}

int TouchControls::dpad_direction(const Widget& w, float x, float y) const {
    float dx = x - (w.x + w.w / 2), dy = y - (w.y + w.h / 2);
    float dead = w.w * 0.12f;
    if (std::fabs(dx) < dead && std::fabs(dy) < dead) return -1;
    if (std::fabs(dx) > std::fabs(dy)) return int(dx > 0 ? PadButton::Right : PadButton::Left);
    return int(dy > 0 ? PadButton::Down : PadButton::Up);
}

float TouchControls::pedal_value(const Widget& w, const Finger& f) const {
    switch (cfg_.pedals) {
    case TouchConfig::Pedals::Full: return 1.0f;
    case TouchConfig::Pedals::Area:
        // Touchscreens without pressure report a constant 1 (or 0): full.
        if (f.pressure <= 0.0f || f.pressure >= 1.0f) return 1.0f;
        return std::max(cfg_.pedal_min, f.pressure);
    case TouchConfig::Pedals::Position: break;
    }
    // Bottom of the pedal = pedal_min, top 20 % = full.
    float t = std::clamp((w.y + w.h - f.y) / (w.h * 0.8f), 0.0f, 1.0f);
    return cfg_.pedal_min + (1.0f - cfg_.pedal_min) * t;
}

// ---------------------------------------------------------------------------
// Fingers
// ---------------------------------------------------------------------------

TouchControls::Finger* TouchControls::find(u64 id) {
    for (Finger& f : fingers_)
        if (f.id == id) return &f;
    return nullptr;
}

bool TouchControls::finger_down(u64 id, float x, float y, float pressure) {
    note_touch();
    if (!visible()) return false;
    // A control that never fades takes its touch as it is, and wakes nothing.
    const int kept = widget_at(x, y);
    const bool keep = kept >= 0 && widgets_[size_t(kept)].keep_shown;
    const bool wake = faded_out() && !keep;
    if (!keep) idle_ = 0; // (fading) shown again, or kept shown
    if (wake) return true; // only brings them back
    std::erase_if(fingers_, [&](const Finger& f) { return f.id == id; });
    int w = widget_at(x, y);
    // On the open screen it looks around (with tilt steering the steering zone is open screen); in
    // the Photo layout it aims and pinches.
    const bool gesture = w < 0 && layout_ == TouchLayout::Photo;
    const bool look = !gesture && (w < 0 || widgets_[size_t(w)].kind == Widget::Kind::Steering) && opens_look(x, y);
    if (w < 0 && !look && !gesture) return false;
    Finger f;
    f.id = id;
    f.widget = look || gesture ? -1 : w;
    f.look = look;
    f.gesture = gesture;
    f.x = f.origin_x = x;
    f.y = f.origin_y = y;
    f.pressure = pressure;
    fingers_.push_back(f);
    return true;
}

void TouchControls::finger_move(u64 id, float x, float y, float pressure) {
    Finger* f = find(id);
    if (!f) return;
    if (f->gesture) {
        // One finger on the open screen drags; with two, the pair's spread pinches (the first two).
        Finger* other = nullptr;
        int n = 0;
        for (Finger& g : fingers_)
            if (g.gesture && !g.released) {
                if (n < 2 && &g != f) other = &g;
                ++n;
            }
        if (n == 1) {
            gesture_.drag_x += x - f->x, gesture_.drag_y += y - f->y;
        } else if (other) {
            const float before = std::hypot(f->x - other->x, f->y - other->y);
            const float after = std::hypot(x - other->x, y - other->y);
            if (before > 1.0f && after > 1.0f) gesture_.pinch *= after / before;
        }
        f->x = x, f->y = y, f->pressure = pressure;
        return;
    }
    f->x = x, f->y = y, f->pressure = pressure;
    if (f->look) return; // looking around until it lifts
    // Buttons and pedals follow a sliding finger (brake -> gas, D-pad -> face
    // buttons); the steering zone and the song buttons keep theirs, and a sliding finger
    // never skips a song or selects reverse (it can slide off reverse onto the pedals).
    using K = Widget::Kind;
    if (widgets_[size_t(f->widget)].kind == K::Steering || widgets_[size_t(f->widget)].kind == K::Action ||
        widgets_[size_t(f->widget)].kind == K::Stick)
        return;
    int w = widget_at(x, y);
    if (w < 0) return;
    const Widget& to = widgets_[size_t(w)];
    if (to.kind != K::Steering && to.kind != K::Action && !to.no_slide) f->widget = w;
}

void TouchControls::finger_up(u64 id) {
    // A tap shorter than a frame must still register as one press.
    if (Finger* f = find(id); f && !f->seen) {
        f->released = true;
        return;
    }
    std::erase_if(fingers_, [&](const Finger& f) { return f.id == id; });
}

void TouchControls::release_all() {
    fingers_.clear();
    pad_ = PadState{};
    held_actions_ = pressed_actions_ = 0;
}

void TouchControls::note_other_input() {
    if (!touch_active_) return;
    touch_active_ = false;
    release_all();
}

void TouchControls::set_fade(bool on) {
    if (on == fade_) return;
    fade_ = on;
    idle_ = 0;
    alpha_ = 1.0f; // shown when the fading starts (the replay after the race) and once it stops
}

bool TouchControls::visible() const {
    if (layout_ == TouchLayout::None || cfg_.mode == TouchConfig::Mode::Off) return false;
    return cfg_.mode == TouchConfig::Mode::On || touch_active_;
}

// ---------------------------------------------------------------------------
// Pad output
// ---------------------------------------------------------------------------

void TouchControls::update(double dt, float roll) {
    if (fade_) {
        // A finger held down keeps them shown; kFadeDelay after the last one they fade out.
        // (A finger on a control that never fades holds nothing up.)
        const bool held = std::any_of(fingers_.begin(), fingers_.end(), [&](const Finger& f) {
            return f.widget < 0 || f.widget >= int(widgets_.size()) || !widgets_[size_t(f.widget)].keep_shown;
        });
        idle_ = held ? 0.0 : idle_ + dt;
        const float step = idle_ < kFadeDelay ? float(dt / kFadeIn) : -float(dt / kFadeOut);
        alpha_ = std::clamp(alpha_ + step, 0.0f, 1.0f);
    }
    pad_ = PadState{};
    for (Widget& w : widgets_) {
        w.active = false;
        w.value = 0.0f;
        w.knob_x = w.kind == Widget::Kind::Stick ? w.x : w.knob_x, w.knob_y = w.kind == Widget::Kind::Stick ? w.y : w.knob_y;
    }
    const u32 was_held = held_actions_;
    held_actions_ = pressed_actions_ = 0;
    if (!visible()) {
        fingers_.clear();
        return;
    }
    pad_.connected = true;
    float lx = 0.0f, ly = 0.0f;
    std::optional<float> look; // the first looking finger's turn (radians, + right)
    for (const Finger& f : fingers_) {
        if (f.gesture) continue; // (take_gesture)
        if (f.look) {
            if (!look) look = std::clamp((f.x - f.origin_x) / kLookRange, -2.0f, 2.0f) * 1.5707964f;
            continue;
        }
        Widget& w = widgets_[size_t(f.widget)];
        switch (w.kind) {
        case Widget::Kind::Button:
            if (w.extra >= 0) pad_.extra |= u8(1u << unsigned(w.extra));
            else press(pad_, w.button, 1.0f);
            w.active = true;
            break;
        case Widget::Kind::Action:
            held_actions_ |= 1u << unsigned(w.action);
            w.active = true;
            break;
        case Widget::Kind::Pedal: {
            float v = pedal_value(w, f);
            press(pad_, w.button, v);
            w.active = true;
            w.value = std::max(w.value, v);
            break;
        }
        case Widget::Kind::DPad:
            if (int d = dpad_direction(w, f.x, f.y); d >= 0) {
                press(pad_, PadButton(d), 1.0f);
                w.active = true;
                w.button = PadButton(d);
            }
            break;
        case Widget::Kind::Stick: { // the knob follows the finger out to the rim: the stick that far
            float dx = f.x - w.x, dy = f.y - w.y;
            const float d = std::hypot(dx, dy);
            if (d > w.w) dx *= w.w / d, dy *= w.w / d;
            lx = dx / w.w, ly = dy / w.w;
            w.active = true;
            w.knob_x = w.x + dx, w.knob_y = w.y + dy;
            break;
        }
        case Widget::Kind::Steering:
            if (cfg_.steering != TouchConfig::Steering::Drag) break;
            {
                float range = cfg_.steer_range * kW;
                lx = std::clamp((f.x - f.origin_x) / range, -1.0f, 1.0f);
                w.active = true;
                w.value = lx;
                w.origin_x = f.origin_x;
                w.origin_y = f.origin_y;
                w.knob_x = f.origin_x + lx * range;
            }
            break;
        }
    }
    if (layout_ == TouchLayout::Driving && cfg_.steering == TouchConfig::Steering::Tilt) {
        // tilt_range degrees of roll steer to full lock.
        float x = std::clamp(roll / (cfg_.tilt_range * std::numbers::pi_v<float> / 180.0f), -1.0f, 1.0f);
        float m = std::fabs(x);
        float dz = cfg_.tilt_deadzone;
        m = m <= dz ? 0.0f : std::min((m - dz) / (1.0f - dz), 1.0f);
        lx = std::copysign(m, x);
        for (Widget& w : widgets_)
            if (w.kind == Widget::Kind::Steering) w.value = lx;
    }
    pad_.set_axis(PadAxis::LX, lx);
    if (layout_ == TouchLayout::Photo) pad_.set_axis(PadAxis::LY, ly);
    // The look as the right stick pushed fully that way (up = ahead; CameraRig::set_look).
    if (look) pad_.set_axis(PadAxis::RX, std::sin(*look)), pad_.set_axis(PadAxis::RY, -std::cos(*look));
    pressed_actions_ = held_actions_ & ~was_held;
    std::erase_if(fingers_, [](const Finger& f) { return f.released; });
    for (Finger& f : fingers_) f.seen = true;
}

} // namespace gt3r
