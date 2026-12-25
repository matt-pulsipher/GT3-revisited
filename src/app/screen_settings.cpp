// Settings: every user-facing config.ini option on tabbed pages (General, Display,
// Audio, Controls, Cameras, Rumble & FFB, Touch, Disc & saves). Changes apply at once
// where the engine can (volume, gamma, vsync, speed units, MSAA, anisotropic filtering, 3D
// resolution, bindings, force feedback, touch layout) and are saved to config.ini
// immediately. Only keys the engine reads are offered; see README "Settings" for
// the key list.

#include "app/app.h"
#include "app/gles_probe.h"
#include "app/save_dialogs.h"
#include "app/screen_online.h"
#include "app/screen_race.h"
#include "app/screen_registry.h"
#include "app/text_keyboard.h"
#include "app/thermal_pacing.h"
#include "app/presence.h"
#include "app/updates.h"

#include "base/build_info.h"
#include "base/file.h"
#include "disc/region.h"
#include "base/log.h"
#include "game/gt_mode.h"
#include "game/gt_mode_menu.h"
#include "game/save_folder.h"
#include "menu/flow/menu_sound.h"
#include "menu/flow/save_page.h"
#include "net/session.h"
#include "platform/document_tree.h"
#include "platform/music_folder.h"
#include "platform/recent_discs.h"
#include "platform/device_test_process.h"
#include "platform/render_scale.h"
#include "platform/user_files.h"
#include "race/cinema_scene.h"
#include "race/exact_setup.h"
#include "sim/exact/program_data.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace gt3r {

namespace {

#if GT3R_XR
enum Tab { kGeneral, kDisplay, kAudio, kControls, kCameras, kFfb, kTouch, kDisc, kVr, kTabCount };
const char* const kTabNames[kTabCount] = {"General", "Display", "Audio",        "Controls", "Cameras",
                                          "Rumble & FFB", "Touch", "Disc & saves", "VR"};
#else
enum Tab { kGeneral, kDisplay, kAudio, kControls, kCameras, kFfb, kTouch, kDisc, kTabCount };
const char* const kTabNames[kTabCount] = {"General", "Display", "Audio",        "Controls",
                                          "Cameras", "Rumble & FFB", "Touch", "Disc & saves"};
#endif
static_assert(kControls == kSettingsTabControls && kDisc == kSettingsTabDisc);

struct Row {
    enum class Kind { Toggle, Choice, Slider, Action, Info, Heading, Preview, Binding };
    Kind kind = Kind::Info;
    std::string label, desc, value;
    std::string comparison; // Info: a second value beside the first on the benchmark page
    bool on = false;       // Toggle
    float frac = 0;        // Slider position 0..1
    bool enabled = true;   // false: shown greyed, changes ignored
    bool dim = false;      // greyed but still adjustable (touch settings on desktop)
    bool restart = false;  // takes effect after a restart (and differs from the running state)
    bool columns = false;  // Heading over binding rows: their column titles
    bool field = false;    // Action: a text field (its value drawn in a box; Cross / a tap types into it)
    std::function<void(int)> change;     // Left/Right
    std::function<void(float)> set_frac; // slider pointer position 0..1
    std::function<void()> activate;      // Cross / tap
    std::function<void()> remove;        // Square (recent discs)
    // Binding: one control of a player's menu pad or race pad, with its live meter, the
    // controller's inputs (`value`) and the keyboard's (`keys`). Square adds an input, Select
    // clears the highlighted column.
    int player = 0;
    bool race = false;
    PadTarget target;
    int action = -1; // a PadAction's chords (its meter: the chord held) instead of `target`
    std::string keys;
    std::function<void()> append, clear;

    bool selectable() const { return kind != Kind::Info && kind != Kind::Heading && kind != Kind::Preview; }
};

std::string percent(float v) { return std::to_string(int(std::lround(v * 100))) + "%"; }

float snap(float v, float lo, float hi, float step) {
    v = std::clamp(v, lo, hi);
    return std::clamp(lo + std::round((v - lo) / step) * step, lo, hi);
}

bool disc_available(const std::string& path) {
    return path.find("://") != std::string::npos || host_path_exists(path);
}

class SettingsScreen : public Screen {
public:
    SettingsScreen(int tab, bool to_game, int focus = 0)
        : tab_(std::clamp(tab, 0, kTabCount - 1)), to_game_(to_game), focus_(focus) {
        // Screenshots / testing: GT3R_SETTINGS_TAB=<0..7> opens that page; GT3R_CAMERA_EDITOR=new (or a
        // camera's id) opens the camera editor on the Cameras page.
        if (const char* t = SDL_getenv("GT3R_SETTINGS_TAB"); t && *t) tab_ = std::clamp(std::atoi(t), 0, kTabCount - 1);
        if (const char* c = SDL_getenv("GT3R_CAMERA_EDITOR"); c && *c) tab_ = kCameras, script_editor_ = c;
    }

    bool clickable(float x, float y) const override {
        if (naming_.active)
            return naming_.keyboard.is_open() ? naming_.keyboard.clickable(x, y)
                                              : naming_.ok.contains(x, y) || naming_.cancel.contains(x, y) ||
                                                    (!naming_.text.empty() && naming_.clear.contains(x, y));
        if (confirm_.active) return confirm_.cancel_rect.contains(x, y) || confirm_.replace_rect.contains(x, y);
        if (capture_.state != Capture::State::Idle) return false; // A is what the binding takes
        if (lay_.back.contains(x, y) || tab_at(x, y) >= 0) return true;
        if (!lay_.list.contains(x, y)) return false;
        const int i = row_at(y);
        return i >= 0 && rows_[size_t(i)].selectable() && rows_[size_t(i)].enabled;
    }

    void on_event(App& app, const SDL_Event& e) override {
        // Back from Android's settings, where music access may have been allowed: the next pick
        // asks again.
        if (e.type == SDL_EVENT_DID_ENTER_FOREGROUND) {
            access_refused_ = false;
            saves_view_.folder.clear(); // the save folder looked at again
            disc_view_.stale = true;    // and the library's images
        }
        if (naming_.active) {
            name_event(app, e);
            return;
        }
        build(app);
        float hx = 0, hy = 0;
        const bool hover = xr_hover(e, hx, hy); // the VR pointer focuses what it is over (ui.h)
        if (confirm_.active) { // a tap answers the replace-Custom question
            if (hover && confirm_.cancel_rect.contains(hx, hy)) confirm_.replace = false;
            if (hover && confirm_.replace_rect.contains(hx, hy)) confirm_.replace = true;
            if (gesture_.feed(e) == Gesture::Result::Tap) {
                if (confirm_.cancel_rect.contains(gesture_.x(), gesture_.y())) answer_confirm(false);
                else if (confirm_.replace_rect.contains(gesture_.x(), gesture_.y())) answer_confirm(true);
            }
            return;
        }
        if (capture_.state != Capture::State::Idle) { // the input goes to the binding
            // A tap or click, Esc or Android Back cancels it (InputManager doesn't capture those).
            const bool back_key = e.type == SDL_EVENT_KEY_DOWN &&
                                  (e.key.scancode == SDL_SCANCODE_ESCAPE || e.key.scancode == SDL_SCANCODE_AC_BACK);
            if (back_key || e.type == SDL_EVENT_MOUSE_BUTTON_DOWN || e.type == SDL_EVENT_FINGER_DOWN)
                end_capture(app);
            return;
        }
        // Delete clears a binding column (the keyboard's Select, Tab, switches sections).
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_DELETE && !e.key.repeat && !focus_tabs_ &&
            sel_ >= 0 && sel_ < int(rows_.size()) && rows_[sel_].enabled && rows_[sel_].clear) {
            rows_[sel_].clear();
            return;
        }
        if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_TAB && !e.key.repeat && !sub_page()) {
            switch_tab(app, (e.key.mod & SDL_KMOD_SHIFT) ? -1 : 1);
            return;
        }
        if (e.type == SDL_EVENT_MOUSE_WHEEL) {
            float dy = e.wheel.y * (e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f);
            scroll_ -= dy * lay_.row_h;
            follow_sel_ = false;
            return;
        }
        if (hover && lay_.list.contains(hx, hy))
            if (int i = row_at(hy); i >= 0 && rows_[i].selectable()) sel_ = i, focus_tabs_ = false;
        switch (gesture_.feed(e)) {
        case Gesture::Result::Down: {
            const float x = gesture_.x(), y = gesture_.y();
            press_ = Press{};
            if (lay_.back.contains(x, y)) press_.back = true;
            else if (int t = tab_at(x, y); t >= 0) press_.tab = t;
            else if (lay_.list.contains(x, y)) {
                press_.in_list = true;
                press_.scroll = scroll_;
                int i = row_at(y);
                if (i >= 0 && rows_[i].selectable()) {
                    press_.row = i;
                    Row& r = rows_[i];
                    // Sliders follow the finger straight away.
                    if (r.kind == Row::Kind::Slider && r.enabled && r.set_frac && x >= lay_.val_x - 12) {
                        sel_ = i;
                        focus_tabs_ = false;
                        dragging_ = i;
                        r.set_frac((x - lay_.val_x) / lay_.slider_w);
                    }
                }
            }
            break;
        }
        case Gesture::Result::DragStart:
        case Gesture::Result::Drag:
            if (dragging_ >= 0 && dragging_ < int(rows_.size()) && rows_[dragging_].set_frac && rows_[dragging_].enabled)
                rows_[dragging_].set_frac((gesture_.x() - lay_.val_x) / lay_.slider_w);
            else if (press_.in_list) {
                scroll_ = press_.scroll - (gesture_.y() - gesture_.start_y());
                follow_sel_ = false;
                press_.row = -1;
            } else {
                press_ = Press{};
            }
            break;
        case Gesture::Result::Tap: {
            Press p = press_;
            press_ = Press{};
            bool was_slider = dragging_ >= 0;
            dragging_ = -1;
            if (p.back && lay_.back.contains(gesture_.x(), gesture_.y())) {
                if (close_sub_page()) return;
                leave(app);
                app.pop();
                return;
            }
            if (p.tab >= 0) {
                if (p.tab != tab_) switch_tab(app, p.tab - tab_);
                focus_tabs_ = false;
                return;
            }
            if (p.row < 0 || p.row >= int(rows_.size()) || was_slider) return;
            sel_ = p.row;
            focus_tabs_ = false;
            Row& r = rows_[p.row];
            if (!r.enabled) return;
            const float x = gesture_.start_x();
            const bool on_value = x >= lay_.val_x - 12;
            switch (r.kind) {
            case Row::Kind::Slider:
                if (on_value && r.set_frac) r.set_frac((x - lay_.val_x) / lay_.slider_w);
                break;
            case Row::Kind::Choice:
                if (on_value && r.change) r.change(x < lay_.val_x + lay_.val_w / 2 ? -1 : 1);
                else if (r.activate) r.activate();
                break;
            case Row::Kind::Toggle:
                if (on_value && r.change) r.change(1); // the switch
                break;
            case Row::Kind::Action:
                if (r.activate) r.activate();
                break;
            case Row::Kind::Binding:
                if (on_value) column_ = x < key_column_x() ? 0 : 1;
                if (r.activate) r.activate();
                break;
            default: break;
            }
            break;
        }
        case Gesture::Result::Up:
            press_ = Press{};
            dragging_ = -1;
            break;
        case Gesture::Result::None: break;
        }
    }

    void update(App& app, double dt) override {
        poll_folder_pick(app);
        // (a benchmark that ends with a result while this page is open: its results)
        const bool bench_running = app.device_test_status().running;
        if (bench_running_ && !bench_running && tab_ == kDisplay) open_bench_page();
        bench_running_ = bench_running;
        poll_camera_file(app);
        if (!script_editor_.empty() && app.vfs()) { // (GT3R_CAMERA_EDITOR)
            std::vector<race::CustomCamera> cams = race::load_custom_cameras(app.config());
            const std::string which = std::exchange(script_editor_, std::string());
            if (which == "new") {
                race::CustomCamera c;
                c.id = new_camera_ = race::new_custom_camera_id(cams);
                c.name = race::new_custom_camera_name(cams);
                app.push(make_camera_editor_screen(app, std::move(c), true));
            } else if (const race::CustomCamera* c = race::find_custom_camera(cams, std::atoi(which.c_str()))) {
                camera_page_ = c->id;
                app.push(make_camera_editor_screen(app, *c, false));
            }
            return;
        }
        if (naming_.active) {
            naming_.blink += dt;
            if (naming_.keyboard.is_open())
                if (TextKeyboard::Result r = naming_.keyboard.update(app.menu(), naming_.pointer.take(), naming_.text);
                    r != TextKeyboard::Result::None)
                    end_naming(app, r == TextKeyboard::Result::Done);
            return;
        }
        build(app);
        // A test sound on the new output device once a switch has landed (sound §1.1).
        if (const SDL_AudioDeviceID d = app.audio().output_device_id(); d != heard_device_) {
            if (heard_device_ && tab_ == kAudio) play_se(app, "cursor");
            heard_device_ = d;
        }
        note_left_ -= dt;
        if (rumble_left_ > 0) { // Test rumble
            rumble_left_ -= dt;
            app.input().set_rumble(rumble_player_, rumble_left_ > 0 ? PadRumble{200, 200} : PadRumble{});
        }
        if (capture_.state != Capture::State::Idle) {
            update_capture(app, dt);
            return;
        }
        const MenuInput& m = app.menu();
        if (confirm_.active) {
            update_confirm(m);
            return;
        }
        if (m.pressed(PadButton::Triangle)) {
            if (close_sub_page()) return;
            leave(app);
            app.pop();
            return;
        }
        if (!sub_page()) { // (a sub-page: its own page, no tabs)
            if (m.pressed(PadButton::L1)) switch_tab(app, -1);
            if (m.pressed(PadButton::R1)) switch_tab(app, 1);
        }

        if (focus_tabs_) {
            if (int h = m.horizontal()) switch_tab(app, h);
            if (m.vertical() > 0 || m.pressed(PadButton::Cross)) {
                focus_tabs_ = false;
                sel_ = first_selectable();
                follow_sel_ = true;
            }
            return;
        }
        if (int v = m.vertical()) {
            move(v);
            follow_sel_ = true;
        }
        if (sel_ < 0 || sel_ >= int(rows_.size())) return;
        Row& r = rows_[sel_];
        if (!r.enabled) return;
        if (int h = m.horizontal(); h && r.change) r.change(h);
        if (m.pressed(PadButton::Cross) && r.activate) r.activate();
        if (m.pressed(PadButton::Square) && r.remove) r.remove();
        if (m.pressed(PadButton::Square) && r.append) r.append();
        if (m.pressed(PadButton::Select) && r.clear) r.clear();
    }

    void render(App& app, Ui& ui) override {
        compute_layout(ui);
        const UiRect& S = ui.safe();
        const bool touch = ui.touch();

        // Top bar: back button, title, keyboard hint.
        ui.fill(0, 0, ui.width(), lay_.bar_bottom, colors::kPanel);
        ui.button(lay_.back, back_label(), false, press_.back && gesture_.active());
        const float title_y = std::floor(lay_.back.y + (lay_.back.h - Ui::kChar) / 2);
        const float title_x = lay_.back.right() + 12;
        ui.text(title_x, title_y, "SETTINGS", colors::kAccent);
        if (sub_page()) // a sub-page: its name after the title, and no tabs
            ui.text(title_x + ui.text_width("SETTINGS"), title_y,
                    Ui::clip("  >  " + page_title_, S.right() - 8 - title_x - ui.text_width("SETTINGS")), colors::kText);
        if (!touch && !sub_page())
            ui.text_right(S.right() - 8, std::floor(lay_.back.y + (lay_.back.h - Ui::kChar) / 2), Ui::prompts_keyboard() ? "{L1|Tab}: section" : "{L1}/{R1}: section",
                          colors::kDim);

        // Tab bar (not on a sub-page).
        if (!sub_page()) {
            for (int t = 0; t < kTabCount; ++t)
                ui.tab(lay_.tabs[t].x, lay_.tabs[t].y, lay_.tabs[t].h, tab_name(t), t == tab_, focus_tabs_ && t == tab_);
            ui.fill(0, lay_.tab_bottom, ui.width(), 1, colors::kOutline);
        }

        // Rows (scrollable).
        const int n = int(rows_.size());
        const UiRect& L = lay_.list;
        const float content = n ? row_top(n) : 0;
        if (follow_sel_ && sel_ >= 0 && sel_ < n && !focus_tabs_) {
            float top = row_top(sel_), bot = top + row_h(sel_);
            // Keep a heading visible with its first row.
            if (sel_ > 0 && rows_[sel_ - 1].kind == Row::Kind::Heading) top = row_top(sel_ - 1);
            if (bench_columns_ >= 0 && sel_ > bench_columns_ && sel_ < bench_end_) top -= row_h(bench_columns_);
            if (top < scroll_) scroll_ = top;
            if (bot > scroll_ + L.h) scroll_ = bot - L.h;
        }
        scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, content - L.h));
        if (focus_tabs_) scroll_ = 0;
        SDL_Rect clip{int(L.x), int(L.y), int(std::ceil(L.w)), int(L.h)};
        SDL_SetRenderClipRect(ui.renderer(), &clip);
        for (int i = 0; i < n; ++i) {
            float y = L.y + row_top(i) - scroll_;
            if (y + row_h(i) < L.y || y > L.bottom()) continue;
            draw_row(app, ui, rows_[i], y, row_h(i), i == sel_ && !focus_tabs_, i == press_.row && gesture_.active());
        }
        // Keep the two results identifiable while scrolling through the comparison.
        if (bench_columns_ >= 0 && scroll_ > row_top(bench_columns_) && scroll_ < row_top(bench_end_)) {
            const float h = row_h(bench_columns_);
            const float y = L.y + std::min(0.0f, row_top(bench_end_) - scroll_ - h);
            ui.fill(L.x, y, L.w, h, colors::kPanel);
            draw_row(app, ui, rows_[bench_columns_], y, h, false, false);
        }
        SDL_SetRenderClipRect(ui.renderer(), nullptr);
        ui.scrollbar({L.x, L.y, S.right() - L.x - 1, L.h}, content, scroll_);

        // Description of the highlighted option.
        const float dy = lay_.desc_y;
        ui.fill(0, dy, ui.width(), ui.height() - dy, Color{22, 24, 31});
        ui.fill(0, dy, ui.width(), 1, colors::kOutline);
        std::string desc = note_left_ > 0 ? note_
                         : focus_tabs_         ? "{Left/Right}: switch section    {Down}: options"
                         : sel_ >= 0 && sel_ < n ? rows_[sel_].desc
                                                 : "";
        std::vector<std::string> lines = Ui::wrap(desc, S.w - 16);
        if (lines.size() > 2) {
            for (size_t k = 2; k < lines.size(); ++k) lines[1] += " " + lines[k];
            lines.resize(2);
            lines[1] = Ui::clip(lines[1], S.w - 16);
        }
        for (size_t i = 0; i < lines.size(); ++i) ui.text(S.x + 8, dy + 4 + float(i) * 11, lines[i], colors::kText);
        if (!touch) ui.footer(footer_hint());
        if (capture_.state != Capture::State::Idle) draw_capture(app.input(), ui);
        if (confirm_.active) draw_confirm(ui);
        if (naming_.active) draw_naming(ui);
    }

    TouchLayout touch_layout() const override { return TouchLayout::None; } // tap and drag work directly
    bool adaptive_ui() const override { return true; }
    // Capturing a binding: no menu input at all (the press is the binding's).
    bool wants_menu_input() const override { return capture_.state == Capture::State::Idle; }
    bool menu_input_any_device() const override { return true; } // any controller choice can be undone

private:
    // Layout, recomputed each frame from the Ui's size (pointer handling uses
    // the last frame's).
    struct Layout {
        UiRect back, list;
        UiRect tabs[kTabCount];
        float bar_bottom = 20, tab_bottom = 40, desc_y = 318;
        float row_h = 18, heading_h = 18, preview_h = 110;
        float label_x = 24, val_x = 330, val_w = 288, slider_w = 200;
        bool short_names = false;
    };
    struct Press {
        bool back = false, in_list = false;
        int tab = -1, row = -1;
        float scroll = 0;
    };

    const char* tab_name(int t) const { return lay_.short_names && t == kFfb ? "Rumble" : kTabNames[t]; }

    void compute_layout(const Ui& ui) {
        const UiRect& S = ui.safe();
        const bool touch = ui.touch();
        Layout& l = lay_;
        const float bar_h = touch ? 30.0f : 20.0f;
        l.bar_bottom = S.y + bar_h;
        l.back = {S.x + 6, S.y + (touch ? 3 : 2), std::max(touch ? 72.0f : 64.0f, ui.tab_width(back_label())),
                  bar_h - (touch ? 6 : 4)};
        const float th = touch ? 28.0f : 16.0f, ty = l.bar_bottom + 4;
        float total = 0;
        l.short_names = false;
        for (int pass = 0; pass < 2; ++pass) {
            total = 0;
            for (int t = 0; t < kTabCount; ++t) total += ui.tab_width(tab_name(t)) + 4;
            if (total <= S.w - 8) break;
            l.short_names = true;
        }
        float tx = S.x + 6;
        for (int t = 0; t < kTabCount; ++t) {
            float w = ui.tab_width(tab_name(t));
            l.tabs[t] = {tx, ty, w, th};
            tx += w + 4;
        }
        l.tab_bottom = sub_page() ? l.bar_bottom : ty + th + 2;
        const float desc_h = 26, footer_h = touch ? 0.0f : 16.0f;
        l.desc_y = S.bottom() - footer_h - desc_h; // (clear of a phone's rounded corners)
        l.list = {S.x, l.tab_bottom + 3, S.w, l.desc_y - l.tab_bottom - 4};
        l.row_h = touch ? 32.0f : 18.0f;
        l.heading_h = touch ? 26.0f : 18.0f;
        l.preview_h = touch ? 104.0f : 96.0f;
        l.label_x = S.x + (touch ? 18 : 16);
        l.val_x = std::floor(S.x + S.w * (touch ? 0.5f : 0.5f));
        l.val_w = S.right() - 16 - l.val_x;
        l.slider_w = std::max(60.0f, l.val_w - (touch ? 64 : 88));
        if (touch) l.val_x += 8, l.slider_w -= 8, l.val_w -= 8; // room for the slider knob
    }

    float row_h(int i) const {
        switch (rows_[i].kind) {
        case Row::Kind::Heading: return lay_.heading_h;
        case Row::Kind::Preview: return lay_.preview_h;
        default: return lay_.row_h;
        }
    }
    float row_top(int i) const { // offset of row i from the top of the list
        float y = 0;
        for (int k = 0; k < i && k < int(rows_.size()); ++k) y += row_h(k);
        return y;
    }
    int row_at(float y) const {
        float off = y - lay_.list.y + scroll_, top = 0;
        for (int i = 0; i < int(rows_.size()); ++i) {
            if (off >= top && off < top + row_h(i)) return i;
            top += row_h(i);
        }
        return -1;
    }
    int tab_at(float x, float y) const {
        if (sub_page()) return -1;
        for (int t = 0; t < kTabCount; ++t) {
            UiRect r = lay_.tabs[t];
            r.y -= 2, r.h += 4; // a little slack for fingers
            if (r.contains(x, y)) return t;
        }
        return -1;
    }

    // --- row builders ------------------------------------------------------

    Row& add(Row::Kind k, std::string label, std::string desc) {
        Row r;
        r.kind = k;
        r.label = std::move(label);
        r.desc = std::move(desc);
        rows_.push_back(std::move(r));
        return rows_.back();
    }

    Row& heading(std::string label) { return add(Row::Kind::Heading, std::move(label), ""); }

    Row& info(std::string label, std::string value, std::string desc = "") {
        Row& r = add(Row::Kind::Info, std::move(label), std::move(desc));
        r.value = std::move(value);
        return r;
    }

    // Toggles, choices and sliders change with Left/Right or a tap on their switch, arrows or track;
    // Cross never changes a setting (a stray press once flipped Analog response).
    Row& toggle(std::string label, std::string desc, bool on, std::function<void(bool)> set) {
        Row& r = add(Row::Kind::Toggle, std::move(label), std::move(desc));
        r.on = on;
        r.change = [set, on](int) { set(!on); };
        return r;
    }

    // `names` are shown; `idx` is the current one. Clamped (not wrapping).
    Row& choice(std::string label, std::string desc, std::vector<std::string> names, int idx,
                std::function<void(int)> set) {
        Row& r = add(Row::Kind::Choice, std::move(label), std::move(desc));
        int n = int(names.size());
        r.value = idx >= 0 && idx < n ? names[idx] : "?";
        r.change = [set, idx, n](int d) {
            int to = std::clamp(idx + d, 0, n - 1);
            if (to != idx) set(to);
        };
        return r;
    }

    // A [video] setting the performance benchmark also chooses: Automatic first, with what it is on this device, then `names` of
    // `words`. `otherwise`: Automatic without a benchmark.
    Row& automatic_choice(App& app, const char* key, std::string label, std::string desc, const std::vector<const char*>& words,
                          std::vector<std::string> names, int now, int otherwise, std::function<void()> changed = {}) {
        const std::string word = app.automatic_value(key, words[size_t(otherwise)]);
        int at = otherwise;
        for (size_t i = 0; i < words.size(); ++i)
            if (word == words[i]) at = int(i);
        names.insert(names.begin(), "Automatic (" + names[size_t(at)] + ")");
        return choice(std::move(label), std::move(desc), std::move(names), app.set_by_hand(key) ? now + 1 : 0,
                      [a = &app, key, words, changed](int i) {
                          a->config().set("video", key, i ? words[size_t(i) - 1] : "auto");
                          a->save_config();
                          if (changed) changed();
                      });
    }

    Row& slider(std::string label, std::string desc, float v, float lo, float hi, float step, std::string text,
                std::function<void(float)> set) {
        Row& r = add(Row::Kind::Slider, std::move(label), std::move(desc));
        r.frac = (v - lo) / (hi - lo);
        r.value = std::move(text);
        r.change = [=](int d) {
            float to = snap(v + d * step, lo, hi, step);
            if (to != v) set(to);
        };
        r.set_frac = [=](float f) {
            float to = snap(lo + std::clamp(f, 0.0f, 1.0f) * (hi - lo), lo, hi, step);
            if (to != v) set(to);
        };
        return r;
    }

    Row& action(std::string label, std::string desc, std::string value, std::function<void()> fn) {
        Row& r = add(Row::Kind::Action, std::move(label), std::move(desc));
        r.value = std::move(value);
        r.activate = std::move(fn);
        return r;
    }

    // --- pages ---------------------------------------------------------------

    void build(App& app) {
        rows_.clear();
        page_title_.clear();
        expert_row_ = bench_row_ = bench_columns_ = -1;
        switch (tab_) {
        case kGeneral: build_general(app); break;
        case kDisplay:
            if (bench_page_) build_bench(app);
            else build_display(app);
            break;
        case kAudio: build_audio(app); break;
        case kControls: build_controls(app); break;
        case kCameras: build_cameras(app); break;
        case kFfb: build_ffb(app); break;
        case kTouch: build_touch(app); break;
        case kDisc: build_disc(app); break;
#if GT3R_XR
        case kVr: build_vr(app); break;
#endif
        default: break;
        }
        if (select_bench_ && bench_row_ >= 0) sel_ = bench_row_, follow_sel_ = true;
        select_bench_ = false;
        if (sel_ < 0 || sel_ >= int(rows_.size()) || !can_focus(rows_[sel_])) sel_ = first_selectable();
        // Opened on a row (make_settings_screen's focus): selected once, the list scrolled to it.
        if (focus_ == kSettingsFocusExpert && tab_ == kGeneral && expert_row_ >= 0)
            sel_ = expert_row_, follow_sel_ = true, focus_ = 0;
    }

    void build_display(App& app) {
        App* a = &app;
        IniDocument& cfg = app.config();
        if (!platform::is_mobile())
            toggle("Fullscreen", "Fill the whole screen; off: a resizable window. F11 also toggles.", app.fullscreen(),
                   [a](bool v) { a->set_fullscreen(v); });
        else
            info("Fullscreen", "Always on this device");

        // [video] aspect: the game's screens (menus, races, movies); ours keep their own layout.
        // Not in VR: the headset's virtual screen is 16:9 and the stereo views have its own FOV.
        bool vr = false;
#if GT3R_XR
        vr = app.xr() != nullptr;
#endif
        if (!vr)
            choice("Aspect ratio",
                   "The shape of the game's picture. 4:3: like on a 4:3 TV. Fill screen: races use the whole "
                   "screen; menus and movies stay 4:3.",
                   {"16:9", "4:3", "Fill screen"}, int(app.aspect()),
                   [a](int i) { a->set_aspect(platform::Aspect(i)); });

        // [video] gamma (App::set_gamma), and a row back to 1 while it is not.
        if (!vr) {
            const float g = app.gamma();
            const bool changed = render::gamma_changes(g);
            char text[24];
            std::snprintf(text, sizeof(text), changed ? "%.2f" : "%.2f (default)", double(g));
            Row& gamma = slider("Gamma",
                                "Lighter or darker shadows and middle tones over the whole picture, to suit your "
                                "screen; black and white stay. Higher is brighter. 1.00: GT3's colors unchanged. "
                                "Screenshots keep GT3's colors.",
                                g, render::kGammaMin, render::kGammaMax, render::kGammaStep, text,
                                [a](float v) { a->set_gamma(v); });
            if (!app.gamma_available()) {
                gamma.enabled = false;
                gamma.desc = "Needs the 3D renderer (turn it on and restart).";
            }
            if (changed)
                action("Reset gamma to 1.00", "Back to GT3's colors, unchanged.", "", [a] { a->set_gamma(1.0f); });
        }

        bool vsync = cfg.get("video", "vsync").value_or("1") != "0";
        if (vr) // (App::apply_frame_limit)
            info("VSync", "Set by the headset", "The headset draws a frame for each of its refreshes.");
        else
            toggle("VSync", "Wait for the display refresh: no tearing. Off: lower input latency.", vsync,
                   [a](bool v) { a->set_vsync(v); });
        if (vr)
            info("Limit to 60 fps", "Not in VR", "The headset draws a frame for each of its refreshes.");
        else
            toggle("Limit to 60 fps",
                   platform::is_mobile() ? "The game runs at 60 Hz. Off: up to the display's fastest rate, for devices that can keep it up."
                                         : "On 120 Hz and faster displays, draw about 60 frames a second (the game runs at 60 Hz). "
                                           "Steadier when the computer is busy.",
                   app.limit_60fps(), [a](bool v) { a->set_limit_60fps(v); });
#if defined(SDL_PLATFORM_ANDROID) && !GT3R_XR
        choice("Thermal control", "Lower the frame rate if the device gets hot or a race can't keep up. "
               "Try faster rates again as it cools.", {"Automatic", "Off"}, thermal_control_setting(cfg) ? 0 : 1,
               [a](int i) { a->set_thermal_control(i == 0); });
#endif
        toggle("FPS counter", "Show the frames drawn per second in a corner of the screen.", app.show_fps(),
               [a](bool v) { a->set_show_fps(v); });

        // The device test (App::start_device_test, app/device_test.cpp): what the settings below start at on this device.
        if (!vr && platform::device_test_available()) {
            const App::DeviceTestStatus st = app.device_test_status();
            Row& test = action("Performance benchmark",
                               "Find recommended graphics settings or measure your current settings on the same race.",
                               st.running ? "Running" : st.done ? "Results" : st.failed ? "Failed" : st.stopped ? "Stopped" : "",
                               [this] { open_bench_page(); });
            test.enabled = app.gpu() && !st.running;
            bench_row_ = int(rows_.size()) - 1;
        }

        // The levels this GPU offers (Mali: off, 4x, 8x), the one in use selected.
        const std::vector<int> levels = app.gpu() ? app.gpu()->msaa_levels() : std::vector<int>{1, 2, 4, 8};
        const int in_use = app.gpu() ? app.gpu()->msaa() : app.msaa();
        const auto level_name = [](int n) { return n > 1 ? std::to_string(n) + "x" : std::string("Off"); };
        // (a level the GPU lacks is drawn as the next lower; 2x as 4x: GpuContext::set_msaa)
        const int automatic = std::atoi(app.automatic_value("msaa", std::to_string(platform::default_msaa(platform::is_mobile()))).c_str());
        const bool no_2x = automatic == 2 && std::find(levels.begin(), levels.end(), 2) == levels.end() &&
                           std::find(levels.begin(), levels.end(), 4) != levels.end();
        int idx = 0, automatic_level = 1;
        std::vector<std::string> names{""};
        for (size_t i = 0; i < levels.size(); ++i) {
            names.push_back(level_name(levels[i]));
            if (in_use >= levels[i]) idx = int(i) + 1;
            if ((no_2x ? 4 : automatic) >= levels[i]) automatic_level = levels[i];
        }
        names[0] = "Automatic (" + level_name(automatic_level) + ")";
        if (!app.set_by_hand("msaa")) idx = 0;
        Row& msaa = choice("Anti-aliasing (MSAA)", "Smooths jagged edges of 3D models. Higher costs more GPU time.", names, idx,
                           [a, levels](int i) {
                               a->config().set("video", "msaa", i ? std::to_string(levels[size_t(i) - 1]) : "auto");
                               if (a->gpu()) a->gpu()->set_msaa(a->msaa());
                               a->save_config();
                           });
        msaa.enabled = app.gpu() != nullptr;
        if (!msaa.enabled) msaa.desc = "Needs the 3D renderer (turn it on and restart).";

        static const int kAniso[] = {1, 2, 4, 8, 16};
        const int aniso = app.gpu() ? app.gpu()->anisotropy()
                          : cfg.get("video", "anisotropy") ? std::atoi(cfg.get("video", "anisotropy")->c_str())
                                                           : 4;
        int aidx = 0;
        for (int i = 0; i < 5; ++i)
            if (aniso >= kAniso[i]) aidx = i;
        Row& af = choice("Anisotropic filtering",
                         "Keeps textures sharp at shallow angles, like the road ahead. Higher costs a little more GPU time.",
                         {"Off", "2x", "4x", "8x", "16x"}, aidx, [a](int i) {
                             a->config().set("video", "anisotropy", std::to_string(kAniso[i]));
                             if (a->gpu()) a->gpu()->set_anisotropy(kAniso[i]);
                             a->save_config();
                         });
        af.enabled = msaa.enabled && app.gpu()->anisotropy_supported();
        if (!msaa.enabled) af.desc = msaa.desc;
        else if (!af.enabled) af.desc = "This GPU has no anisotropic filtering.";

        Row& tc = toggle("Texture compression",
                         "Large textures of mod cars and texture packs (512 x 512 and up, without transparency) take a "
                         "quarter of the video memory, for a slight loss of quality. Takes effect on models loaded from now on.",
                         app.texture_compression(), [a](bool on) { a->set_texture_compression(on); });
        tc.enabled = msaa.enabled && app.gpu()->texture_compression_supported();
        if (!msaa.enabled) tc.desc = msaa.desc;
        else if (!tc.enabled) tc.desc = "This GPU has no texture compression the game can use.";

        // Auto sits among the fixed sizes at the scale it picks, so Left is always lower.
        int win_w = 0, win_h = 0;
        SDL_GetWindowSizeInPixels(app.window(), &win_w, &win_h);
        const float auto_scale = app.automatic_render_scale();
        // Above 100% (supersampling): the sizes this screen allows (platform::supersample_limit).
        static const char* const kScales[] = {"0.5", "0.6", "0.7", "0.75", "0.8", "0.9",
                                              "1.0", "1.25", "1.5", "2.0", "3.0", "4.0"};
        const float limit = platform::supersample_limit(float(win_w), float(win_h));
        std::vector<std::string> svalues, snames;
        for (const char* v : kScales) {
            const float f = std::strtof(v, nullptr);
            if (f > limit + 1e-3f) break;
            if (auto_scale <= f && std::find(svalues.begin(), svalues.end(), "auto") == svalues.end())
                svalues.push_back("auto"), snames.push_back("Auto (" + percent(auto_scale) + ")");
            svalues.push_back(v), snames.push_back(percent(f));
        }
        std::optional<float> rs = platform::parse_render_scale(cfg.get("video", "render_scale").value_or("auto"));
        int sidx = int(std::find(svalues.begin(), svalues.end(), "auto") - svalues.begin());
        if (rs) {
            float best = 9;
            for (int i = 0; i < int(svalues.size()); ++i)
                if (svalues[size_t(i)] != "auto")
                    if (float d = std::fabs(std::strtof(svalues[size_t(i)].c_str(), nullptr) - *rs); d < best)
                        best = d, sidx = i;
        }
        std::string scale_desc = "Resolution of 3D views vs. the screen. Lower is faster on phones.";
        if (limit > 1.0f)
            scale_desc += " Above 100% renders larger and scales down: smoother edges and sharper textures for much "
                          "more GPU time and memory.";
        Row& scale = choice("3D resolution", scale_desc, snames, sidx, [a, svalues](int i) {
            a->config().set("video", "render_scale", svalues[size_t(i)]);
            a->apply_render_scale();
            a->save_config();
        });
        scale.enabled = app.gpu() != nullptr;
        if (!scale.enabled) scale.desc = msaa.desc;

        std::string dyn_desc = "Adjusts 3D resolution to keep the frame rate steady. Auto starts at the recommended size "
                               "and can rise to the full screen resolution. A fixed size sets the upper limit.";
        if (const render::DynamicScale* d = app.dynamic_scale()) dyn_desc += " Now " + percent(d->scale()) + ".";
        Row& dyn = toggle("Dynamic resolution", dyn_desc, app.dynamic_resolution(),
                          [a](bool v) { a->set_dynamic_resolution(v); });
        dyn.enabled = scale.enabled;
        if (!dyn.enabled) dyn.desc = msaa.desc;

        Row& detail = automatic_choice(app, "car_detail", "Car detail in races",
                                       "Original: distant cars switch to GT3's simpler models. High: more cars keep their sharpest "
                                       "model and textures while your device holds 60 fps. Full: every car, however far away.",
                                       {"original", "high", "full"}, {"Original", "High", "Full"}, int(app.car_detail()),
                                       int(render::default_car_detail(platform::is_mobile())));
        detail.enabled = scale.enabled;
        if (!detail.enabled) detail.desc = msaa.desc;

        Row& glod = toggle("Generate LODs for mod cars",
                           "Generates simplified mid- and far-distance models on load for high-poly mod cars that do not "
                           "include their own LODs. Used when Car detail in races is Original or High. Takes effect at the "
                           "next race.",
                           app.generate_mod_lods(), [a](bool v) {
                               a->config().set("video", "generate_mod_lods", v ? "on" : "off");
                               a->save_config();
                           });
        glod.enabled = scale.enabled;
        if (!glod.enabled) glod.desc = msaa.desc;

        Row& rims = toggle("Showroom wheels in races",
                           "Cars up close get the detailed rims and tires of the car menus. Off: GT3's race "
                           "wheels, flat rims with painted spokes.",
                           app.showroom_wheels(), [a](bool v) {
                               a->config().set("video", "showroom_wheels", v ? "on" : "off");
                               a->save_config();
                           });
        rims.enabled = scale.enabled;
        if (!rims.enabled) rims.desc = msaa.desc;

        Row& reflections = automatic_choice(app, "car_reflections", "Car reflections",
                                            "Reflect passing scenery on cars in races. Off uses sky and ground colors for better "
                                            "performance. Automatic follows the benchmark.",
                                            {"on", "off"}, {"On", "Off"}, app.car_reflections_on() ? 0 : 1, 0);
        reflections.enabled = scale.enabled;
        if (!reflections.enabled) reflections.desc = msaa.desc;

        // [video] car_reflection_method = auto | pixel | triangle (App::car_reflections; render/car_reflections.h)
        {
            const bool mobile = platform::is_mobile();
            const bool stencil = app.gpu() && app.gpu()->stencil(), supported = app.gpu() && app.gpu()->stencil_supported();
            const render::CarReflections now = app.car_reflections();
            std::string desc = "How strongly each spot of a car's paint and glass reflects. Per pixel: as GT3 weighs it, spot by "
                               "spot (a little more GPU time). Per triangle: estimated over each triangle as the car loads. "
                               "Automatic: per pixel on computers, per triangle on phones and tablets. Cars take it as they load.";
            if (const std::string note = render::car_reflections_note(now, mobile, stencil, supported); !note.empty())
                desc += " Now " + note + ".";
            Row& refl = choice("Car reflection method", desc, render::car_reflections_choices(mobile, stencil, supported), int(now),
                               [a](int i) {
                                   a->config().set("video", "car_reflection_method",
                                                   render::car_reflections_word(render::CarReflections(i)));
                                   a->save_config();
                               });
            refl.enabled = scale.enabled;
            if (!refl.enabled) refl.desc = msaa.desc;
        }

        // [video] scenery_sort = auto | on | off (App::scenery_sort; GpuContext::scenery_sort)
        {
            Row& order = choice("Scenery draw order",
                                "Grouped: the course's solid scenery is drawn grouped by model and texture, which costs "
                                "phones and tablets less GPU and driver time. Distant surfaces at the same depth can then "
                                "show the other way around. Game's order: as the game draws it. Automatic: grouped on "
                                "phones and tablets, the game's order on computers.",
                                {platform::is_mobile() ? "Automatic (grouped)" : "Automatic (game's order)", "Grouped", "Game's order"},
                                int(app.scenery_sort()),
                                [a](int i) { a->set_scenery_sort(render::ScenerySort(i)); });
            order.enabled = scale.enabled;
            if (!order.enabled) order.desc = msaa.desc;
        }

        Row& sharp = toggle("Sharp cars and prizes in menus",
                            platform::is_mobile()
                                ? "Cars and prizes in the menus are drawn at your screen's resolution, except license "
                                  "cards and trophies. Off: at the game's own 640x448, like the menu art."
                                : "Cars, trophies and other prizes in the menus are drawn at your screen's resolution. "
                                  "Off: at the game's own 640x448, like the menu art.",
                            app.sharp_menu_models(), [a](bool v) {
                                a->config().set("video", "sharp_menu_models", v ? "on" : "off");
                                a->save_config();
                            });
        sharp.enabled = scale.enabled;
        if (!sharp.enabled) sharp.desc = msaa.desc;

        // [video] heat_haze = on | off (default off; RaceScreen::add_screen_passes)
        Row& haze = toggle("Heat haze in replays",
                           "GT3's heat shimmer over some trackside camera shots in replays, on some courses.",
                           to_lower(cfg.get("video", "heat_haze").value_or("off")) == "on", [a](bool v) {
                               a->config().set("video", "heat_haze", v ? "on" : "off");
                               a->save_config();
                           });
        haze.enabled = scale.enabled;
        if (!haze.enabled) haze.desc = msaa.desc;

        // [video] replay_vignette = on | off (default on; RaceScreen::add_screen_passes)
        Row& vig = toggle("Vignette in replays", "GT3's darker picture corners in replays and demos, on some courses.",
                          to_lower(cfg.get("video", "replay_vignette").value_or("on")) != "off", [a](bool v) {
                              a->config().set("video", "replay_vignette", v ? "on" : "off");
                              a->save_config();
                          });
        vig.enabled = scale.enabled;
        if (!vig.enabled) vig.desc = msaa.desc;

        // [video] replay_trail = on | off (default on; RaceScreen's DrawOptions::trail)
        Row& trail = toggle("Motion trail in replays",
                            "GT3's fading afterimage after some camera cuts in replays, so moving cars smear.",
                            to_lower(cfg.get("video", "replay_trail").value_or("on")) != "off", [a](bool v) {
                                a->config().set("video", "replay_trail", v ? "on" : "off");
                                a->save_config();
                            });
        trail.enabled = scale.enabled;
        if (!trail.enabled) trail.desc = msaa.desc;

        // [video] depth_of_field = off | standard | high (App::depth_of_field)
        static const char* const kDof[] = {"off", "standard", "high"};
        const std::string dof = app.depth_of_field();
        Row& focus = choice("Depth of field in replays",
                            "GT3's soft focus in replays and demos, on some courses. Standard: GT3's own blur, "
                            "quick on phones. High: smoother on sharp screens, and much slower on phones.",
                            {"Off", "Standard", "High"}, dof == "off" ? 0 : dof == "standard" ? 1 : 2, [a](int i) {
                                a->config().set("video", "depth_of_field", kDof[i]);
                                a->save_config();
                            });
        focus.enabled = scale.enabled;
        if (!focus.enabled) focus.desc = msaa.desc;

        // [video] weather_effects = auto | full | reduced | off (race/weather.h): mod courses' weather, from the next race
        {
            static const char* const kWeather[] = {"auto", "full", "reduced", "off"};
            Row& weather = choice("Weather effects",
                                  "Rain, lightning and storm light on mod courses that ask for them. Full: heavy rain as "
                                  "the course asks. Reduced: fewer raindrops, for phones and tablets. Off: no rain, no "
                                  "flashes, no thunder, the course's own light. Automatic: full on computers, reduced on "
                                  "phones and tablets. From the next race.",
                                  {platform::is_mobile() ? "Automatic (reduced)" : "Automatic (full)", "Full", "Reduced", "Off"},
                                  int(render::weather_effects_setting(cfg)), [a](int i) {
                                      a->config().set("video", "weather_effects", kWeather[i]);
                                      a->save_config();
                                  });
            weather.enabled = scale.enabled;
            if (!weather.enabled) weather.desc = msaa.desc;
        }

        // [video] lighting_shading = original | hdr | full, tire_spray = original | volumetric (race/cinema_scene.h):
        // the optional passes, which need Vulkan or Metal. Their pipelines are built in the background as one is
        // switched on (App::prepare_rendering_passes); a race started before they are ready shows GT3's picture until then.
        const bool passes_run = app.gpu() && app.gpu()->cinema_supported();
        const race::RenderingPasses passes = app.rendering_passes(); // (with the benchmark's Automatic choice)
        const bool passes_on = scale.enabled && passes_run;
        const std::string passes_off = !scale.enabled ? msaa.desc : "Needs Vulkan or Metal (not OpenGL ES).";
        Row& lighting = automatic_choice(app, "lighting_shading", "Lighting & shading",
                                         "Original: GT3's own lighting. HDR & bloom: a wider range of brightness, with bright "
                                         "lights and the sky glowing softly. Full: also shaded paint and road, headlamps and "
                                         "street lamps that light what is around them, soft car shadows and motion blur. For "
                                         "fast graphics hardware.",
                                         {"original", "hdr", "full"}, {"Original", "HDR & bloom", "Full"}, int(passes.lighting), 0,
                                         [a] { a->prepare_rendering_passes(); });
        lighting.enabled = passes_on;
        if (!passes_on) lighting.desc = passes_off;
        Row& rt = automatic_choice(app, "ray_tracing", "Ray tracing",
                                   "Off: rasterized shadows and reflections. Shadows only: ray-traced sun and headlight shadows. "
                                   "Standard: adds ray-traced reflections on car paint, glass and wet roads. Full: full-resolution "
                                   "shadows and reflections plus 1-bounce global illumination and contact occlusion.",
                                   {"off", "shadows", "standard", "full"}, {"Off", "Shadows only", "Standard", "Full"}, int(passes.ray_tracing), 0,
                                   [a] { a->prepare_rendering_passes(); });
        rt.enabled = passes_on && passes.full();
        if (!passes_on) rt.desc = passes_off;
        else if (!passes.full()) rt.desc = "Needs Lighting & shading set to Full.";
        Row& spray = choice("Tire spray & dust",
                            "Original: GT3's own puffs. Volumetric: spray, dust and snow thrown up by the tires and "
                            "swirling in the cars' wake. For fast graphics hardware.",
                            {"Original", "Volumetric"}, passes.volumetric_spray ? 1 : 0, [a](int i) {
                                a->config().set("video", "tire_spray", i == 1 ? "volumetric" : "original");
                                a->save_config();
                                a->prepare_rendering_passes();
                            });
        spray.enabled = passes_on;
        if (!passes_on) spray.desc = passes_off;

        // [video] gpu = auto | gles | gles_driver | 0 (App::init)
        const std::string gpu_cfg = to_lower(cfg.get("video", "gpu").value_or("auto"));
        const bool gpu_off = gpu_cfg == "0" || gpu_cfg == "off";
#if GT3R_GLES
        // Automatic, each OpenGL ES that opens on this computer (app/gles_probe.h: they appear
        // once the probes answer, in about a second) and Off; the one the setting names always,
        // so the row shows it.
        std::vector<std::string> gpu_values = {"auto"}, gpu_labels = {"Automatic"};
        bool chosen_missing = false; // the setting names an OpenGL ES that does not open here
        auto offer = [&](const char* value, const char* label, GlesKind kind) {
            const std::optional<bool> opens = gles_opens(kind, app.gpu());
            if (gpu_cfg == value) chosen_missing = opens == false;
            if (opens.value_or(false) || gpu_cfg == value) gpu_values.push_back(value), gpu_labels.push_back(label);
        };
#ifdef SDL_PLATFORM_WINDOWS
        offer("gles", "OpenGL ES (ANGLE)", GlesKind::Angle);
        offer("gles_driver", "OpenGL ES (driver)", GlesKind::Driver);
        const char* gpu_desc = "Automatic: SDL_GPU (Vulkan), or OpenGL ES on GPUs without Vulkan. OpenGL ES: tried "
                               "first, through ANGLE (Direct3D 11) or the graphics driver's own. "
                               "Off: 2D-only fallback for systems without a working GPU driver.";
#else
        offer("gles", "OpenGL ES", GlesKind::Driver);
        const char* gpu_desc = "Automatic: SDL_GPU (Vulkan), or OpenGL ES on GPUs without Vulkan. OpenGL ES: tried "
                               "first. Off: 2D-only fallback for systems without a working GPU driver.";
#endif
        gpu_values.push_back("0");
        gpu_labels.push_back("Off");
        int gpu_idx = gpu_off ? int(gpu_values.size()) - 1 : 0;
        for (size_t i = 1; i + 1 < gpu_values.size(); ++i)
            if (gpu_cfg == gpu_values[i]) gpu_idx = int(i);
        Row& gpu = choice("3D renderer", gpu_desc, gpu_labels, gpu_idx, [a, gpu_values](int i) {
            a->config().set("video", "gpu", gpu_values[size_t(i)]);
            a->save_config();
        });
        // A chosen OpenGL ES that is not the one running (SDL_GPU, or the other kind on Windows).
        const bool gles_chosen = gpu_cfg == "gles" || gpu_cfg == "gles_driver";
        const bool gles_running = app.gpu() && app.gpu()->gles();
        gpu.restart = gpu_off != (app.gpu() == nullptr) || (gles_chosen && app.gpu() && !gles_running);
#ifdef SDL_PLATFORM_WINDOWS
        if (gles_chosen && gles_running && render::gles::angle() != (gpu_cfg == "gles")) gpu.restart = true;
#endif
        if (chosen_missing) {
            gpu.restart = false;
            gpu.desc = "Not available on this computer: the game uses the next renderer that works.";
        }
#else
        Row& gpu = toggle("3D renderer (SDL_GPU)", "Off: 2D-only fallback for systems without a working GPU driver.",
                          !gpu_off, [a](bool v) {
                              a->config().set("video", "gpu", v ? "auto" : "0");
                              a->save_config();
                          });
        gpu.restart = gpu_off != (app.gpu() == nullptr);
#endif
        if (gpu.restart) gpu.desc = "Takes effect after restarting GT3 Revisited.";
#if GT3R_GLES
        if (app.gpu() && app.gpu()->gles()) info("Graphics driver", render::gles::description());
        else
#endif
            if (app.gpu()) info("Graphics driver", app.gpu()->driver_name());
        info("2D renderer", SDL_GetRendererName(app.renderer()));
        app.log_display(); // (built after each change: the line once it differs)
    }

#if GT3R_XR
    // [vr]: the headset (xr::Settings).
    void build_vr(App& app) {
        App* a = &app;
        xr::Session* x = app.xr();
        // [vr] runtime: on a PC with more than one kind of VR software (GpuOptions::xr_runtime).
        const std::vector<std::pair<std::string, std::string>> runtimes = xr::Session::runtime_choices();
        if (!runtimes.empty()) {
            std::vector<std::string> keys{"auto"}, names{"Automatic"};
            for (const auto& [key, name] : runtimes) keys.push_back(key), names.push_back(name);
            const std::string now = to_lower(app.config().get("vr", "runtime").value_or("auto"));
            int ri = 0;
            for (size_t i = 0; i < keys.size(); ++i)
                if (keys[i] == now) ri = int(i);
            choice("Headset software",
                   "The VR software the game runs in, from its next start. Automatic: the one Windows uses for VR; "
                   "SteamVR instead while it is running, if that one has no headset.",
                   names, ri, [a, keys](int i) {
                       a->config().set("vr", "runtime", keys[size_t(i)]);
                       a->save_config();
                   });
        }
        if (!x) {
            info("Headset", "Not in use",
                 "No VR headset found when the game started; it runs in a window. Start your headset's software "
                 "first, then the game.");
            return;
        }
        if (!x->runtime_name().empty()) info("Running in", x->runtime_name());
        const xr::Settings s = x->settings();
        auto apply = [a](const xr::Settings& n) { a->set_xr_settings(n); };
        toggle("Races in 3D", "Drive in stereo from the car's seat or behind it. Off: races on the screen, like menus.",
               s.stereo, [apply, s](bool v) {
                   xr::Settings n = s;
                   n.stereo = v;
                   apply(n);
               });
        toggle("Level horizon", "In-car view: follow the car's heading only, not its pitch and roll (gentler).",
               s.level_horizon, [apply, s](bool v) {
                   xr::Settings n = s;
                   n.level_horizon = v;
                   apply(n);
               });
        slider("Body roll", "In-car views: how much of the car's body roll you roll with. 0%: level side to side, "
               "still pitching with the car.",
               s.body_roll, 0, 1, 0.1f, std::to_string(int(std::lround(s.body_roll * 100))) + "%", [apply, s](float v) {
                   xr::Settings n = s;
                   n.body_roll = v;
                   apply(n);
               }).enabled = !s.level_horizon;
        toggle("Car body in the in-car view", "See your car's bonnet and body around you. Off: GT3's camera alone.",
               s.show_car, [apply, s](bool v) {
                   xr::Settings n = s;
                   n.show_car = v;
                   apply(n);
               });
        choice("Windows from inside", "In-car views with the car's body: GT3's dark-tinted glass, or none.",
               {"Clear", "Tinted"}, s.clear_windows ? 0 : 1, [apply, s](int i) {
                   xr::Settings n = s;
                   n.clear_windows = i == 0;
                   apply(n);
               });
        choice("Steering", "Wheel: squeeze both grips and turn the controllers like a steering wheel.",
               {"Thumbstick", "Wheel"}, s.wheel ? 1 : 0, [apply, s](int i) {
                   xr::Settings n = s;
                   n.wheel = i == 1;
                   apply(n);
               });
        static const int kDegrees[] = {180, 270, 360, 540, 900};
        int di = 0;
        for (int i = 0; i < 5; ++i)
            if (s.wheel_degrees >= kDegrees[i]) di = i;
        choice("Wheel rotation", "Degrees from full left to full right lock.", {"180", "270", "360", "540", "900"},
               di, [apply, s](int i) {
                   xr::Settings n = s;
                   n.wheel_degrees = kDegrees[i];
                   apply(n);
               }).enabled = s.wheel;
        auto metres = [](float v) {
            char b[16];
            std::snprintf(b, sizeof(b), "%.1f m", double(v));
            return std::string(b);
        };
        slider("Screen size", "Width of the virtual screen for menus and replays.", s.screen_width, 1.2f, 6.0f, 0.2f,
               metres(s.screen_width), [apply, s](float v) {
                   xr::Settings n = s;
                   n.screen_width = v;
                   apply(n);
               });
        slider("Screen distance", "How far away the virtual screen is.", s.screen_distance, 1.0f, 6.0f, 0.2f,
               metres(s.screen_distance), [apply, s](float v) {
                   xr::Settings n = s;
                   n.screen_distance = v;
                   apply(n);
               });
        slider("HUD size", "Width of the race display panel in front of the car.", s.hud_width, 0.6f, 3.0f, 0.1f,
               metres(s.hud_width), [apply, s](float v) {
                   xr::Settings n = s;
                   n.hud_width = v;
                   apply(n);
               });
        slider("HUD distance", "How far ahead the race display panel floats.", s.hud_distance, 0.6f, 3.0f, 0.1f,
               metres(s.hud_distance), [apply, s](float v) {
                   xr::Settings n = s;
                   n.hud_distance = v;
                   apply(n);
               });
        auto seat = [](float v) {
            char b[16];
            std::snprintf(b, sizeof(b), "%+.2f m", double(v));
            return std::string(b);
        };
        auto metres2 = [](float v) {
            char b[16];
            std::snprintf(b, sizeof(b), "%.2f m", double(v));
            return std::string(b);
        };
        choice("Seat side",
               "In-car views: the seat you sit in. Match the car: the seat the car's own driver sits in, as its model "
               "shows; without one, the side of its maker's country, or the center.",
               {"Center", "Left", "Right", "Match the car"}, int(s.seat_side), [apply, s](int i) {
                   xr::Settings n = s;
                   n.seat_side = xr::SeatSide(i);
                   apply(n);
               });
        slider("Seat side distance", "How far a left or right seat is from the middle of the car.", s.seat_offset, 0.1f, 0.6f,
               0.02f, metres2(s.seat_offset), [apply, s](float v) {
                   xr::Settings n = s;
                   n.seat_offset = v;
                   apply(n);
               }).enabled = s.seat_side != xr::SeatSide::Center;
        slider("Seat height", "In-car views: your eyes above or below the car's camera.", s.seat_height, -0.6f, 0.6f, 0.02f,
               seat(s.seat_height), [apply, s](float v) {
                   xr::Settings n = s;
                   n.seat_height = v;
                   apply(n);
               });
        slider("Seat forward", "In-car views: your eyes ahead of or behind the car's camera.", s.seat_forward, -0.6f, 0.6f,
               0.02f, seat(s.seat_forward), [apply, s](float v) {
                   xr::Settings n = s;
                   n.seat_forward = v;
                   apply(n);
               });
        const std::vector<float>& rates = x->refresh_rates();
        if (!rates.empty()) {
            std::vector<std::string> names;
            int ri = 0;
            for (size_t i = 0; i < rates.size(); ++i) {
                names.push_back(std::to_string(int(std::lround(rates[i]))) + " Hz");
                if (std::fabs(rates[i] - float(s.refresh_hz)) < std::fabs(rates[size_t(ri)] - float(s.refresh_hz))) ri = int(i);
            }
            std::vector<float> rv = rates;
            choice("Refresh rate", "Higher is smoother and needs more from the headset.", names, ri, [apply, s, rv](int i) {
                xr::Settings n = s;
                n.refresh_hz = int(std::lround(rv[size_t(i)]));
                apply(n);
            });
        }
        static const float kScales[] = {0.7f, 0.8f, 0.9f, 1.0f, 1.1f, 1.2f};
        int si = 0;
        for (int i = 0; i < 6; ++i)
            if (std::fabs(kScales[i] - s.eye_scale) < std::fabs(kScales[si] - s.eye_scale)) si = i;
        Row& res = choice("3D resolution", "Of the headset's recommended size. Takes effect after a restart.",
                          {"70%", "80%", "90%", "100%", "110%", "120%"}, si, [apply, s](int i) {
                              xr::Settings n = s;
                              n.eye_scale = kScales[i];
                              apply(n);
                          });
        (void)res;
        if (!platform::is_mobile())
            toggle("Window view centered",
                   "The computer's window shows a race from the left eye. On: centered where your head looks. Off: "
                   "the eye's whole picture, whose middle points a little to the left.",
                   s.window_crop, [apply, s](bool v) {
                       xr::Settings n = s;
                       n.window_crop = v;
                       apply(n);
                   });
        action("Recenter view",
               "Puts the seat and the screen where you are looking now. F9 does it too, and so do the inputs you "
               "give it in Controls.",
               "", [x] { x->recenter(); });
        info("Eyes", std::to_string(x->eye(0).width) + " x " + std::to_string(x->eye(0).height) + " pixels");
    }
#endif

    void build_audio(App& app) {
        App* a = &app;
        AudioEngine& au = app.audio();
        bool disc = app.vfs() != nullptr;
        // Phones and headsets send the sound where the system says (SDL lists only the
        // system device there).
        if (platform::is_mobile()) {
            info("Output device", "Chosen by the system");
        } else if (au.ok()) {
            std::vector<std::string> devs = {""}; // "": the system default
            for (const std::string& d : AudioEngine::playback_devices()) devs.push_back(d);
            const std::string& want = au.output_device();
            int idx = int(std::find(devs.begin(), devs.end(), want) - devs.begin());
            const bool missing = idx == int(devs.size());
            if (missing) devs.push_back(want); // remembered device that isn't connected right now
            std::vector<std::string> shown = devs;
            const char* def = SDL_GetAudioDeviceName(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK);
            shown[0] = def && *def ? std::string("System default: ") + def : "System default";
            if (missing) shown[size_t(idx)] += " (not connected)";
            choice("Output device",
                   missing ? "Not connected: playing on the system default until it is."
                           : "Select the speakers or headphones to use for game audio.",
                   shown, idx, [a, devs](int i) {
                       a->audio().set_output_device(devs[size_t(i)]);
                       a->save_config();
                   });
        }
        slider("Music volume",
               disc ? "Soundtrack and menu music. Changing it plays a preview track." : "Soundtrack and menu music.",
               au.music_volume(), 0, 1, 0.05f, percent(au.music_volume()), [this, a](float v) {
                   a->audio().set_music_volume(v);
                   start_preview(*a);
                   a->save_config();
               });
        slider("Sound effects", "Engines, tyres, crashes and menu sounds.", au.sfx_volume(), 0, 1, 0.05f,
               percent(au.sfx_volume()), [this, a](float v) {
                   a->audio().set_sfx_volume(v);
                   play_se(*a, "cursor");
                   a->save_config();
               });
        toggle("Surround cue", "GT3's rear-speaker phase trick for Pro Logic decoders. Off for stereo.",
               au.voices().surround_cue(), [a](bool v) {
                   a->audio().voices().set_surround_cue(v);
                   a->config().set("audio", "surround_cue", v ? "on" : "off");
                   a->save_config();
               });
        {
            const int idx = int(au.voices().interpolation());
            choice("Sample interpolation",
                   "How the game's sound samples are smoothed. PS2 (Gaussian) is the console's own soft sound; "
                   "Cubic is clearer at the same cost. Sinc is the cleanest, with no harshness on high revs, "
                   "and uses more CPU: pick Cubic on slower phones.",
                   {"PS2 (Gaussian)", "Cubic", "Sinc"}, idx, [a](int i) {
                       static const char* names[] = {"gaussian", "cubic", "sinc"};
                       a->audio().voices().set_interpolation(VoiceMixer::Interpolation(i));
                       a->config().set("audio", "interpolation", names[i]);
                       a->save_config();
                   });
            static const int limits[] = {VoiceMixer::kVoices, 64, 96, 128, VoiceMixer::kMaxVoices};
            const int lim = au.voices().voice_limit();
            int li = 0;
            for (int k = 0; k < 5; ++k)
                if (limits[k] <= lim) li = k;
            choice("Simultaneous sounds",
                   "How many sounds can play at once. 46 is the PS2's limit: in a full field, quieter sounds are cut "
                   "to make room. More keep them; only sounds actually playing cost CPU, so the limit itself is free.",
                   {"46 (PS2)", "64", "96", "128", "256"}, li, [a](int i) {
                       a->audio().voices().set_voice_limit(limits[i]);
                       a->config().set("audio", "voices", std::to_string(limits[i]));
                       a->save_config();
                   });
        }
        if (!au.ok()) info("Audio device", "Not available", "No audio output device was found.");
        // Ours ([music] next_race; race/race_audio.h RaceMusic::set_first_song).
        const bool same = race::same_song_next_race(app.config().get("music", "next_race").value_or(""));
        choice("Music at race start",
               "Play the next track or restart the last track when a race or replay begins.",
               {"Next track", "Repeat last track"}, same ? 1 : 0, [a](int i) {
                   a->config().set("music", "next_race", i == 1 ? "same" : "next");
                   a->save_config();
               });
        build_music(app);
    }

    // Your music (race/custom_music.h): the folder, what is in it, the pause screen's song.
    void build_music(App& app) {
        App* a = &app;
        heading("Your music");
        const race::MusicLibrary& lib = app.music_library();
        const std::string folder = app.music_folder();
        const bool chosen = app.music_folder_chosen();
        const char* formats = "Supported formats include MP3, FLAC, WAV and Ogg. Select Original, Custom or Both "
                              "in Options > Favorite Music List.";
        // Phones and tablets: the chosen folder by its name (its path is long), the game's as the
        // Files app shows it.
        const bool mobile = platform::is_mobile();
        std::string shown = folder;
        while (shown.size() > 1 && (shown.back() == '/' || shown.back() == '\\')) shown.pop_back();
        if (mobile) shown = shown.substr(shown.find_last_of("/\\") + 1);
        action("Music folder", std::string("Choose a folder. Music plays directly from it. ") + formats,
               chosen ? shown : mobile ? "GT3 Revisited > music" : "Default", [this, a] { choose_music_folder(*a); });
        if (chosen)
            action("Use default music folder", "Use the music folder in the app data directory.", "",
                   [a] { a->set_music_folder(""); });
        // Phones and tablets open only the game's folder (in the Files app).
        if (!mobile || !chosen)
            action("Open music folder",
                   mobile ? "Opens it in the Files app (GT3 Revisited > music), to copy songs in."
                          : "Shows it in the file manager, to copy songs in.",
                   "", [this, a] { open_music_folder(*a); });
        // Android: reading audio files not allowed (refused, or turned off in its settings).
        if (access_refused_ || (chosen && !app.music_access()))
            action("Allow music access", "Opens Android's settings for the game: Permissions > Music and audio > Allow.", "",
                   [this] {
                       if (platform::open_app_settings()) return;
                       note_ = "Could not open Android's settings";
                       note_left_ = 4;
                   });
        std::string songs = lib.scanning() ? "Looking for songs..."
                            : lib.has_songs() ? std::to_string(lib.songs().size()) + (lib.songs().size() == 1 ? " song" : " songs")
                                              : "None yet";
        // Files in other formats (AAC, Opus...) and damaged ones are skipped: say so, as they are
        // missing from the list.
        if (!lib.scanning()) {
            if (chosen && !app.music_access()) songs = "Music access is off";
            else if (!lib.folder_found() && !app.music_folder().empty()) songs = "Folder not found";
            else if (lib.capped()) songs += " (library limit reached)";
            const size_t skipped = lib.unplayable() + lib.broken();
            if (skipped)
                songs += " (" + std::to_string(skipped) + (skipped == 1 ? " file" : " files") + " skipped: " +
                         (lib.broken() ? "damaged, or not MP3, FLAC, WAV or Ogg)" : "not MP3, FLAC, WAV or Ogg)");
        }
        info("Songs", songs);
        action("Rescan music folder", "Reads the music folder again.", "", [a] { a->music_library().rescan(); });
        toggle("Show track on pause",
               "The race song's title and artist on the pause screen, with {L1}/{R1} to skip, and for a moment after "
               "a skip while driving.",
               app.show_song(), [a](bool v) {
                   a->config().set("music", "show_song", v ? "on" : "off");
                   a->save_config();
               });
    }

    // The save folder (game/save_folder.h): GT Mode's saves and the replays.
    void build_saves(App& app) {
        App* a = &app;
        heading("Saves and replays");
        const bool chosen = app.save_folder_chosen();
        const bool mobile = platform::is_mobile();
        const bool picked = platform::is_document_tree_path(app.save_folder()); // Android's
        // Looked at again when the folder changes or the game comes back to the foreground (a
        // picked folder's name and access are its provider's).
        if (saves_view_.folder != app.save_folder()) {
            saves_view_.folder = app.save_folder();
            saves_view_.reachable = app.save_folder_reachable();
            std::string shown = saves_view_.folder;
            while (shown.size() > 1 && (shown.back() == '/' || shown.back() == '\\')) shown.pop_back();
#if defined(SDL_PLATFORM_ANDROID)
            if (picked) shown = platform::document_tree_name(platform::document_tree_of(shown));
            if (picked && shown.empty()) shown = "Selected folder";
#endif
            // Phones and tablets: the chosen folder by its name, the game's as the Files app shows it.
            if (mobile && !picked) shown = shown.substr(shown.find_last_of("/\\") + 1);
            if (!chosen) shown = mobile ? "GT3 Revisited" : "Default";
            saves_view_.shown = std::move(shown);
        }
        Row& r = action("Save folder",
                        to_game_ ? "Return to the main menu to change your save folder."
                                 : "Choose a folder for GT Mode saves and replays. The game uses any existing saves in that "
                                   "folder. If it has none, the game copies your saves there.",
                        saves_view_.shown, [this, a] { choose_save_folder(*a); });
        r.enabled = !to_game_;
        if (chosen && !saves_view_.reachable)
            info("Folder access", "Unavailable",
                 "Check the drive and folder permissions. Choose the folder again or restore the default.");
        if (chosen) {
            Row& back = action("Use default save folder",
                               "Use the default folder. If it has no saves, the game copies yours there.",
                               "", [this, a] { use_save_folder(*a, ""); });
            back.enabled = !to_game_;
        }
        // Phones and tablets open only the game's folder (in the Files app).
        if (!picked && (!mobile || !chosen))
            action("Open save folder",
                   mobile ? "Opens it in the Files app (GT3 Revisited > saves)." : "Open the folder in your file manager.", "",
                   [this, a] {
                       const std::string dir = a->save_folder() + "saves";
                       host_make_dir(dir);
                       if (platform::open_user_folder(dir, a->data_dir())) return;
                       note_ = "Could not open " + dir;
                       note_left_ = 4;
                   });
        // The log file (base/log_file.h), in the user data folder.
        action("Open log folder",
               "Include gt3r.log with bug reports. After a crash, also include gt3r.prev.log from the previous session. "
               "The logs omit your username from file paths.",
               "", [this, a] {
                   if (platform::open_user_folder(a->data_dir(), a->data_dir())) return;
                   note_ = "Could not open " + a->data_dir();
                   note_left_ = 4;
               });
    }

    void choose_save_folder(App& app) {
        if (folder_picking_ || to_game_) return;
        if (!platform::start_folder_pick(app.window(), app.save_folder_chosen() ? app.save_folder() : std::string(),
                                         platform::FolderUse::Saves)) {
            note_ = "Could not open the folder picker";
            note_left_ = 4;
            return;
        }
        folder_picking_ = true;
        folder_use_ = platform::FolderUse::Saves;
        app.input().hold_background(true); // macOS: the dialog's sheet takes the window's focus
    }

    void use_save_folder(App& app, const std::string& path) {
        game::SaveFolderCopy copied;
        if (!app.set_save_folder(path, &copied)) {
            note_ = "Could not copy saves and replays. The save folder has not changed.";
        } else if (copied.saves || copied.replays) {
            note_ = "Copied " + std::to_string(copied.saves) + (copied.saves == 1 ? " save, " : " saves, ") +
                    std::to_string(copied.replays) + (copied.replays == 1 ? " replay" : " replays");
        } else {
            note_ = path.empty() ? "Restored the default save folder" : "Save folder changed";
        }
        note_left_ = 6;
    }

    void open_music_folder(App& app) {
        if (platform::open_user_folder(app.music_folder(), app.data_dir())) return;
        note_ = "Could not open " + app.music_folder();
        note_left_ = 4;
    }

    void choose_music_folder(App& app) {
        if (folder_picking_) return;
        if (!platform::start_folder_pick(app.window(), app.music_folder())) {
            note_ = "Could not open the folder picker";
            note_left_ = 4;
            return;
        }
        folder_picking_ = true;
        folder_use_ = platform::FolderUse::Music;
        app.input().hold_background(true); // macOS: the dialog's sheet takes the window's focus
    }

    void poll_folder_pick(App& app) {
        // Also a picker left open by an earlier Settings page: it is answered here.
        std::optional<platform::FolderAnswer> answer = platform::take_folder_pick();
        if (!answer) return;
        folder_picking_ = false;
        app.input().hold_background(false);
        using Kind = platform::FolderAnswer::Kind;
        if (folder_use_ == platform::FolderUse::Saves) {
            switch (answer->kind) {
            case Kind::Picked: use_save_folder(app, answer->path); return;
            case Kind::Cancelled: return;
            case Kind::NotKept: note_ = "That folder's app doesn't let the game keep using it: choose another"; break;
            default: note_ = "Could not open the folder picker"; break;
            }
            note_left_ = 6;
            return;
        }
        access_refused_ = answer->kind == Kind::NoAccess;
        switch (answer->kind) {
        case Kind::Picked: app.set_music_folder(answer->path); return;
        case Kind::Cancelled: break;
        case Kind::NoAccess: note_ = "Music access not allowed: Allow music access opens Android's settings"; break;
        case Kind::Elsewhere: note_ = "Choose a folder on this device or its memory card (not in a cloud drive)"; break;
        case Kind::NotKept: // (save folders only)
        case Kind::Failed: note_ = "Could not open the folder picker"; break;
        }
        if (answer->kind != Kind::Cancelled) note_left_ = 6;
        app.follow_music_folder(false); // access may have been allowed before a cancel
    }

    void build_controls(App& app) {
        App* a = &app;
        InputManager& in = app.input();
        // Settings for every player first, above the players' long binding lists.
        heading("All players");
        {
            bool original = to_lower(app.config().get("race", "analog_response").value_or("linear")) == "original";
            choice("Analog response",
                   "Linear: sticks, triggers, wheels, touch and tilt steer and press exactly as far as you do. "
                   "Original: GT3's DualShock 2 curves (a dead zone in the stick's centre, pedals full from a light press).",
                   {"Linear", "Original"}, original ? 1 : 0, [a](int i) {
                       a->config().set("race", "analog_response", i == 1 ? "original" : "linear");
                       a->save_config();
                   });
            // [input] background: desktop only (phones and tablets run one app at a time; a
            // headset always reads its controllers).
            if (!platform::is_mobile())
                toggle("Controllers in the background",
                       "Controllers and wheels keep driving the game while another window is in front, as on a "
                       "second monitor. The keyboard works only in the game's window.",
                       in.background(), [a](bool v) {
                           a->input().set_background(v);
                           a->save_config();
                       });
#ifdef SDL_PLATFORM_WINDOWS
            // [input] xbox_driver: SDL takes it at start (App::init).
            {
                Row& xbox = choice("Xbox controllers",
                                   "Raw Input: impulse triggers. XInput: no impulse triggers; try it if an Xbox "
                                   "controller misbehaves.",
                                   {"Raw Input", "XInput"}, in.xbox_rawinput() ? 0 : 1, [a](int i) {
                                       a->input().set_xbox_rawinput(i == 0);
                                       a->save_config();
                                   });
                xbox.restart = in.xbox_rawinput() != SDL_GetHintBoolean(SDL_HINT_JOYSTICK_RAWINPUT, false);
                if (xbox.restart) xbox.desc = "Takes effect after restarting GT3 Revisited.";
            }
#endif
            // The credit PromptFont asks for (third_party/fonts/promptfont).
            info("Button icons", "PromptFont by Yukari \"Shinmera\" Hafner");
            info("", "Available at https://shinmera.com/promptfont");
        }
        for (int p = 0; p < InputManager::kMaxPlayers; ++p) {
            heading(p == 0 ? "Player 1" : "Player 2 (split screen)");
            {
                // Auto, each connected pad or wheel, a remembered one that isn't connected, Keyboard only.
                std::vector<std::string> filters = {"auto"};
                for (const std::string& d : in.device_names())
                    if (std::find(filters.begin(), filters.end(), d) == filters.end()) filters.push_back(d);
                const std::string& filter = in.device_filter(p);
                // A name from the config that isn't a connected device's whole name: kept as it is.
                const bool named = !in.keyboard_only(p) && filter != "auto" &&
                                   std::find(filters.begin(), filters.end(), filter) == filters.end();
                if (named) filters.push_back(filter);
                // Keyboard only needs a keyboard (none on a headset, a Steam Deck, a couch PC).
#if GT3R_XR
                const bool keyboard_only = false;
#else
                const bool keyboard_only = SDL_HasKeyboard();
#endif
                if (keyboard_only || in.keyboard_only(p)) filters.push_back(InputManager::kKeyboardOnly);
                int idx = 0;
                for (size_t i = 0; i < filters.size(); ++i)
                    if (filters[i] == filter) idx = int(i);
                std::vector<std::string> shown = filters;
                shown.front() = "Auto: " + in.device_name(p);
                if (filters.back() == InputManager::kKeyboardOnly) shown.back() = "Keyboard only";
                if (named && in.kind(p) == DeviceKind::Keyboard)
                    for (std::string& s : shown)
                        if (s == filter) s += " (not connected)";
                choice("Controller",
                       "Left/Right. Auto takes a connected steering wheel, otherwise the first free controller. The "
                       "buttons below follow the device in use (controller, wheel or keyboard).",
                       shown, idx, [a, p, filters](int i) {
                           a->input().set_device_filter(p, filters[size_t(i)]);
                           a->save_config();
                       });
            }

            {
                // Modern, GT3 original, and Custom while custom race controls are kept: choosing a
                // layout keeps them for later.
                static const char* const kLayouts[] = {"modern", "gt3"};
                const bool kept = in.has_custom(p, true), in_use = in.is_race_custom(p);
                std::vector<std::string> rnames = {"Modern", "GT3 original"};
                if (kept) rnames.push_back("Custom");
                const int ridx = in_use ? 2 : in.race_layout(p) == "gt3" ? 1 : 0;
                std::string desc = in_use ? "Custom race controls are in use (below). Modern or GT3 original keeps them "
                                            "for later."
                                          : "Modern: triggers gas/brake, Cross/Square shift, Triangle view. GT3 original: "
                                            "the race reads the menu buttons. Back paddles shift in both.";
                if (kept && !in_use) desc += " Your custom set is kept: choose Custom to use it.";
                choice("Race controls", desc, rnames, ridx, [a, p](int i) {
                    if (i == 2) a->input().use_custom(p, true);
                    else a->input().set_race_layout(p, kLayouts[i]);
                    a->save_config();
                });
            }

            if (!in.keyboard_only(p))
                toggle("Keyboard",
                       in.keyboard_fallback(p)
                           ? "Off, but no controller drives player 1, so the keyboard still does."
                           : "The keyboard also drives this player (alongside the controller).",
                       in.keyboard_enabled(p),
                       [a, p](bool v) {
                           a->input().set_keyboard(p, v);
                           a->save_config();
                       });
            if (!in.keyboard_only(p)) {
                const float dz = in.steering_deadzone(p);
                slider(in.wheel_steering(p) ? "Wheel steering dead zone" : "Steering dead zone",
                       "Races. How far the steering moves off the centre before the car steers. A wheel and other "
                       "controllers each keep their own.",
                       dz, 0, InputManager::kSteeringDeadzoneMax, 0.01f, percent(dz), [a, p](float v) {
                           a->input().set_steering_deadzone(p, v);
                           a->save_config();
                       });
            }
            {
                const float c = in.steering_curve(p);
                char text[24];
                std::snprintf(text, sizeof(text), std::fabs(c - 1.0f) < 0.005f ? "%.1f (linear)" : "%.1f", double(c));
                slider(in.wheel_steering(p) ? "Wheel steering curve" : "Steering curve",
                       "Races. 1.0 steers as far as you turn. Higher: finer near the centre (a wheel set to a small "
                       "rotation). Lower: quicker off the centre (a large rotation). Full lock stays at the end. A "
                       "wheel and other controllers each keep their own.",
                       c, InputManager::kSteeringCurveMin, InputManager::kSteeringCurveMax, 0.1f, text,
                       [a, p](float v) {
                           a->input().set_steering_curve(p, v);
                           a->save_config();
                       });
            }
#if !GT3R_XR
            if (!platform::is_mobile()) {
                using MS = InputManager::MouseSteering;
                const MS ms = in.mouse_steering(p);
                choice("Mouse steering",
                       "Races. The mouse steers like a wheel: the cursor's place across the window, its middle "
                       "straight ahead. Steer + pedals: the left button accelerates, the right one brakes. Adds "
                       "to the race controls in use.",
                       {"Off", "Steer", "Steer + pedals"}, int(ms), [a, p](int i) {
                           a->input().set_mouse_steering(p, MS(i));
                           a->save_config();
                       });
                if (ms != MS::Off) {
                    const float w = in.mouse_steering_width(p);
                    slider("Mouse steering width",
                           "How much of the window's width the mouse moves across from full lock left to full "
                           "lock right. Smaller: quicker steering.",
                           w, InputManager::kMouseWidthMin, InputManager::kMouseWidthMax, 0.05f, percent(w),
                           [a, p](float v) {
                               a->input().set_mouse_steering_width(p, v);
                               a->save_config();
                           });
                }
            }
#endif
            binding_rows(app, p);
        }
    }

    // A player's controls, inline under their settings: the race actions in driving order, then
    // the DualShock 2's buttons and sticks (the menu pad, which the game's menus read).
    void binding_rows(App& app, int p) {
        App* a = &app;
        InputManager& in = app.input();
        const std::string who = p == 0 ? "Player 1 " : "Player 2 ";
        auto button = [](PadButton b) {
            PadTarget t;
            t.kind = PadTarget::Kind::Button;
            t.button = b;
            return t;
        };
        auto axis = [](PadAxis x, InputSource::Half half = InputSource::Half::Full) {
            PadTarget t;
            t.kind = PadTarget::Kind::Axis;
            t.axis = x;
            t.half = half;
            return t;
        };
        const bool gt3 = in.race_uses_menu_pad(p);
        heading(who + "race controls").columns = true;
        // Ours: the look around after Look back. Its stick on the whole axes, buttons and keys on
        // Look left / right (RX's halves; behind is Look back's).
        for (const PadTarget& t : {button(PadButton::Cross), button(PadButton::Square), button(PadButton::R2),
                                   button(PadButton::L2), button(PadButton::Circle), button(PadButton::Triangle),
                                   button(PadButton::R1), button(PadButton::L1), axis(PadAxis::RX),
                                   axis(PadAxis::RY), axis(PadAxis::RX, InputSource::Half::Negative),
                                   axis(PadAxis::RX, InputSource::Half::Positive), button(PadButton::Start),
                                   axis(PadAxis::LX), button(PadButton::Left), button(PadButton::Right),
                                   button(PadButton::R3)}) {
            // Look left / right lists its stick only: its halves have rows of their own.
            Row& r = binding(app, p, true, t, t.kind == PadTarget::Kind::Axis && t.axis == PadAxis::RX);
            if (!gt3) continue;
            // GT3 original: the race reads the menu pad, so the menu button's inputs drive it. R3 (the
            // right stick's click) looks back as well as L1 (race::look_back_held), so no input shows
            // the overlay.
            const bool look_back = t.kind == PadTarget::Kind::Button && t.button == PadButton::L1;
            if (look_back) {
                auto with_r3 = [&](std::string& column, BindingSet s) {
                    const std::string r3 = inputs(in, p, in.bindings(p, true, s), button(PadButton::R3));
                    if (!r3.empty()) column += (column.empty() ? "" : ", ") + r3;
                };
                if (in.kind(p) != DeviceKind::Keyboard) with_r3(r.value, BindingSet::Controller);
                with_r3(r.keys, BindingSet::Keyboard);
                r.label += " (L1, R3)";
                r.desc = "GT3 original: the race reads the menu buttons, so this is L1's and R3's (the right stick's "
                         "click). Editing it makes custom race controls from GT3 original plus the change.";
                continue;
            }
            if (t.kind == PadTarget::Kind::Button && t.button == PadButton::R3) {
                r.value.clear(), r.keys.clear();
                r.desc = "GT3 original: the menu buttons' R3 looks back, so nothing shows the overlay. Editing it "
                         "makes custom race controls from GT3 original plus the change.";
                continue;
            }
            r.label += " (" + target_name(t) + ")";
            r.desc = "GT3 original: the race reads the menu buttons, so this is " + target_name(t) +
                     "'s. Editing it makes custom race controls from GT3 original plus the change.";
        }
        // Ours: a clutch pedal (sim::exact::pedal_clutch) and an H-pattern shifter's gates (race/h_shifter.h), whatever the
        // race layout; none by default.
        heading(who + "clutch and H-pattern shifter").columns = true;
        {
            Row& r = binding(app, p, true, clutch_target());
            r.desc = "A clutch pedal (or a trigger or button), for MT: once bound, you work the clutch. Pressed home it "
                     "opens; let it out to pull away. The engine never stalls. Unbound, the game works the clutch for you.";
            if (gt3) r.desc += " Editing it makes custom race controls from GT3 original plus the change.";
            if (!r.value.empty() || !r.keys.empty()) clutch_take_up(app, p); // (bound: where on its travel it takes up)
        }
        for (int g = 1; g <= kGearSlotCount; ++g) {
            Row& r = binding(app, p, true, gear_slot(g % kGearSlotCount)); // 1 .. 7, then R
            r.desc = "An H-pattern shifter's gate (or any button standing in for one), for MT: the car shifts "
                     "into this gear, one gear at a time as GT3 shifts. Neutral keeps the gear; a tapped "
                     "button's gear is still reached. Gear R: the throttle drives in reverse while held.";
            if (gt3) r.desc += " Editing it makes custom race controls from GT3 original plus the change.";
        }
        // Ours: the race song controls (chords), whatever the race layout.
        heading(who + "song controls").columns = true;
        for (PadAction act : {PadAction::NextSong, PadAction::PreviousSong}) action_binding(app, p, act);
#if GT3R_XR
        if (app.xr()) {
            heading(who + "headset").columns = true;
            action_binding(app, p, PadAction::RecenterView);
        }
#endif
        heading(who + "menu buttons").columns = true;
        {
            static const char* const kKinds[] = {"Controller layout", "Wheel layout", "Keyboard layout",
                                                 "Joystick (bind its inputs)"};
            const bool kept = in.has_custom(p, false), in_use = in.is_custom(p);
            std::vector<std::string> names = {kKinds[size_t(in.kind(p))]};
            if (kept) names.push_back("Custom");
            choice("Menu buttons",
                   in_use  ? "Custom menu buttons are in use (below). The layout keeps them for later."
                   : kept ? "The DualShock 2's buttons, as the game's menus read them. Your custom set is kept: "
                            "choose Custom to use it."
                          : "The DualShock 2's buttons, as the game's menus read them.",
                   names, in_use ? 1 : 0, [a, p](int i) {
                       if (i == 1) a->input().use_custom(p, false);
                       else a->input().reset_bindings(p);
                       a->save_config();
                   });
        }
        for (size_t i = 0; i < kPadButtonCount; ++i) binding(app, p, false, button(PadButton(i)));
        for (size_t i = 0; i < kPadAxisCount; ++i) binding(app, p, false, axis(PadAxis(i)));
    }

    // Where a bound clutch takes up on its travel: two linked ends (setting one past the other pushes it along).
    void clutch_take_up(App& app, int p) {
        App* a = &app;
        const float g = app.input().clutch_grip(p), e = app.input().clutch_engaged(p);
        slider("Clutch starts to grip at",
               "Races. How far the clutch pedal or trigger is pulled in where the clutch starts to grip as you let it "
               "out. Pulled in further than this, the clutch is fully disconnected. 100%: only all the way in.",
               g, InputManager::kClutchGapMin, 1, 0.01f, percent(g) + " pulled in", [a, p](float v) {
                   a->input().set_clutch_grip(p, v);
                   a->save_config();
               });
        slider("Clutch fully engaged at",
               "Races. How far it is pulled in where the clutch is fully connected: let out past this, the trigger "
               "no longer changes anything. Between the two the clutch slips. 0%: only when fully released.",
               e, 0, 1 - InputManager::kClutchGapMin, 0.01f, percent(e) + " pulled in", [a, p](float v) {
                   a->input().set_clutch_engaged(p, v);
                   a->save_config();
               });
    }

    static std::string target_name(const PadTarget& t) {
        static const char* const kAxes[] = {"Left stick X", "Left stick Y", "Right stick X", "Right stick Y"};
        if (t.kind == PadTarget::Kind::Axis)
            return std::string(kAxes[size_t(t.axis)]) +
                   (t.half == InputSource::Half::Negative ? " -" : t.half == InputSource::Half::Positive ? " +" : "");
        return std::string(pad_button_name(t.button));
    }

    // A control's inputs in one set, as the player's device names them ("Cross", "Right paddle").
    // An axis lists its halves' inputs too ("-A, +D"), unless `exact`; a half lists its own.
    static std::string inputs(const InputManager& in, int player, const Profile& prof, const PadTarget& t,
                              bool exact = false) {
        std::string out;
        for (const Binding& b : prof.bindings) {
            const bool same_half = t.kind == PadTarget::Kind::Axis && (exact || t.half != InputSource::Half::Full);
            const bool match = b.target.kind == t.kind &&
                               (t.kind == PadTarget::Kind::Button ? b.target.button == t.button
                                : t.kind == PadTarget::Kind::Gear   ? b.target.gear == t.gear
                                : t.kind == PadTarget::Kind::Clutch ? true
                                                                    : b.target.axis == t.axis) &&
                               (!same_half || b.target.half == t.half);
            if (!match) continue;
            if (!out.empty()) out += ", ";
            if (b.target.kind == PadTarget::Kind::Axis && b.target.half != InputSource::Half::Full && !same_half)
                out += b.target.half == InputSource::Half::Positive ? "+" : "-";
            out += in.describe(player, b.source);
        }
        return out;
    }

    // `exact`: an axis whose halves have rows of their own lists only its whole-axis inputs (inputs()).
    Row& binding(App& app, int p, bool race, const PadTarget& t, bool exact = false) {
        App* a = &app;
        InputManager& in = app.input();
        const std::string label = race ? std::string(race_action_name(t)) : target_name(t);
        Row& r = add(Row::Kind::Binding, label,
                     "{Cross}, then the new input: a key replaces the keyboard's, anything else the controller's "
                     "(Esc, Back or a tap cancels). {Square} adds one. {Select|Delete} clears the highlighted column "
                     "({Left/Right}).");
        r.player = p;
        r.race = race;
        r.target = t;
        r.value = in.kind(p) == DeviceKind::Keyboard ? "" : inputs(in, p, in.bindings(p, race, BindingSet::Controller), t, exact);
        r.keys = inputs(in, p, in.bindings(p, race, BindingSet::Keyboard), t, exact);
        r.activate = [a, this, p, race, t, label] {
            guard_edit(*a, p, race, [this, p, race, t, label] { start_capture(p, race, t, false, label); });
        };
        r.append = [a, this, p, race, t, label] {
            guard_edit(*a, p, race, [this, p, race, t, label] { start_capture(p, race, t, true, label); });
        };
        r.change = [this](int d) { column_ = d > 0 ? 1 : 0; };
        r.clear = [a, this, p, race, t] {
            const BindingSet set = column_ == 0 ? BindingSet::Controller : BindingSet::Keyboard;
            guard_edit(*a, p, race, [a, p, race, t, set] {
                if (race) a->input().clear_race_target(p, t, set);
                else a->input().clear_target(p, t, set);
                a->save_config();
            });
        };
        return r;
    }

    // An action's chords, in the two columns like a button's inputs.
    Row& action_binding(App& app, int p, PadAction act) {
        App* a = &app;
        InputManager& in = app.input();
        const std::string label(pad_action_name(act));
        Row& r = add(Row::Kind::Binding, label,
                     std::string(act == PadAction::RecenterView ? "Puts the seat and the screen where you are looking now."
                                                                : "In races, while a race song plays.") +
                         " {Cross}, then hold the inputs together and let go: keys, or a "
                         "controller's buttons, triggers and stick directions (up to 4; they may share other controls). "
                         "{Square} adds one. {Select|Delete} clears the highlighted column ({Left/Right}).");
        r.player = p;
        r.action = int(act);
        auto chords = [&](BindingSet set) {
            std::string out;
            for (const Chord& c : in.actions(p).of(act))
                if (c.set() == set) out += (out.empty() ? "" : ", ") + in.describe(p, c);
            return out;
        };
        r.value = in.kind(p) == DeviceKind::Keyboard ? "" : chords(BindingSet::Controller);
        r.keys = chords(BindingSet::Keyboard);
        r.activate = [this, p, act, label] { start_chord_capture(p, act, false, label); };
        r.append = [this, p, act, label] { start_chord_capture(p, act, true, label); };
        r.change = [this](int d) { column_ = d > 0 ? 1 : 0; };
        r.clear = [a, this, p, act] {
            a->input().clear_action(p, act, column_ == 0 ? BindingSet::Controller : BindingSet::Keyboard);
            a->save_config();
        };
        return r;
    }

    // An edit while a layout is chosen makes new custom bindings from it plus the edit. When custom
    // ones are kept, that replaces them: ask first, Cancel focused.
    void guard_edit(App& app, int p, bool race, std::function<void()> edit) {
        InputManager& in = app.input();
        const bool in_use = race ? in.is_race_custom(p) : in.is_custom(p);
        if (in_use || !in.has_custom(p, race)) {
            edit();
            return;
        }
        static const char* const kKinds[] = {"the controller layout", "the wheel layout", "the keyboard layout",
                                             "no buttons"};
        confirm_.text = race ? std::string("Replace your custom race controls with ") +
                                   (in.race_layout(p) == "gt3" ? "GT3 original" : "Modern") + " plus this change?"
                             : std::string("Replace your custom menu buttons with ") + kKinds[size_t(in.kind(p))] +
                                   " plus this change?";
        confirm_.yes = std::move(edit);
        confirm_.yes_label = "Replace";
        confirm_.replace = false; // Cancel focused
        confirm_.active = true;
    }

    // The replace-Custom question: Left/Right and Cross, Triangle cancels, or a tap on a button.
    void update_confirm(const MenuInput& m) {
        if (m.horizontal()) confirm_.replace = m.horizontal() > 0;
        if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) confirm_.active = false;
        if (m.pressed(PadButton::Cross)) answer_confirm(confirm_.replace);
    }

    void answer_confirm(bool replace) {
        confirm_.active = false;
        if (replace && confirm_.yes) confirm_.yes();
        confirm_.yes = nullptr;
    }

    void draw_confirm(Ui& ui) {
        const bool touch = ui.touch(); // (finger-sized buttons)
        const float w = std::min(440.0f, ui.width() - 24), h = touch ? 92.0f : 78.0f;
        const float x = std::floor((ui.width() - w) / 2), y = std::floor((ui.height() - h) / 2);
        ui.fill(x, y, w, h, colors::kPanel);
        ui.frame(x, y, w, h, colors::kAccent);
        ui.text_center_in(x, w, y + 14, Ui::elide(confirm_.text, w - 16), colors::kText);
        const float bw = touch ? 140.0f : 120.0f, bh = touch ? 34.0f : 22.0f, by = y + h - bh - 12;
        confirm_.cancel_rect = {x + w / 2 - bw - 8, by, bw, bh};
        confirm_.replace_rect = {x + w / 2 + 8, by, bw, bh};
        ui.button(confirm_.cancel_rect, "Cancel", !confirm_.replace, false);
        ui.button(confirm_.replace_rect, confirm_.yes_label, confirm_.replace, false);
    }

    // --- binding capture ---------------------------------------------------------------------

    struct Capture {
        enum class State { Idle, WaitRelease, Capturing };
        State state = State::Idle;
        int player = 0;
        bool race = false, append = false;
        PadTarget target;
        std::string what;
        double timer = 0;
        int action = -1; // a PadAction's chord
    };

    void start_capture(int player, bool race, const PadTarget& t, bool append, const std::string& what) {
        capture_ = Capture{Capture::State::WaitRelease, player, race, append, t, what, 1.5};
    }

    void start_chord_capture(int player, PadAction act, bool append, const std::string& what) {
        capture_ = Capture{Capture::State::WaitRelease, player, false, append, PadTarget{}, what, 1.5, int(act)};
    }

    void update_capture(App& app, double dt) {
        InputManager& in = app.input();
        capture_.timer -= dt;
        if (capture_.state == Capture::State::WaitRelease) {
            // The press that started it is let go first (on whichever device Settings reads); a
            // stick resting off centre doesn't hold it up for long.
            auto at_rest = [](const PadState& s) {
                bool rest = s.buttons == 0;
                for (u8 v : s.axes) rest &= std::abs(int(v) - 128) < 40;
                return rest;
            };
            if ((at_rest(in.any_device_pad()) && at_rest(in.pad(capture_.player))) || capture_.timer <= 0) {
                // Another device than theirs is named on the binding.
                if (capture_.action >= 0) in.begin_chord_capture(capture_.player);
                else in.begin_capture(capture_.player);
                capture_.state = Capture::State::Capturing;
                capture_.timer = 6.0;
            }
            return;
        }
        if (capture_.action >= 0) {
            if (std::optional<Chord> c = in.poll_chord()) {
                in.bind_action(capture_.player, PadAction(capture_.action), *c, !capture_.append);
            } else if (in.capturing() && (capture_.timer > 0 || !in.chord_so_far().empty())) {
                return; // still waiting, or the chord is still held
            }
            end_capture(app);
            return;
        }
        if (auto c = in.poll_capture()) {
            const bool bound =
                capture_.race ? in.bind_race(capture_.player, capture_.target, c->source, !capture_.append, c->rest)
                              : in.bind(capture_.player, capture_.target, c->source, !capture_.append, c->rest);
            if (!bound) {
                const PadAxis axis = capture_.target.axis;
                note_ = !capture_.race           ? "A button or key can't move a stick both ways: use the D-pad rows."
                        : axis == PadAxis::RX ? "A button or key can't look both ways: bind it to Look left or Look right."
                        : axis == PadAxis::RY ? "A button or key can't look both ways: bind it to Look back."
                                              : "A button or key can't steer both ways: bind it to Steer left or Steer right.";
                note_left_ = 4;
            }
        } else if (capture_.timer > 0 && in.capturing()) {
            return; // still waiting (Esc or Back ends the capture: capturing() turns false)
        }
        end_capture(app);
    }

    void end_capture(App& app) {
        app.input().cancel_capture();
        capture_.state = Capture::State::Idle;
        app.menu().suppress(); // the captured (or cancelling) press isn't also a menu press
        app.save_config();
    }

    void draw_capture(const InputManager& in, Ui& ui) const {
        const float w = 400, h = 70, x = std::floor((ui.width() - w) / 2), y = std::floor((ui.height() - h) / 2);
        ui.fill(x, y, w, h, colors::kPanel);
        ui.frame(x, y, w, h, colors::kAccent);
        if (capture_.state == Capture::State::WaitRelease) {
            ui.text_center_in(x, w, y + 20, "Release all inputs...", colors::kText);
            return;
        }
        if (capture_.action >= 0) {
            ui.text_center_in(x, w, y + 12, (capture_.append ? "Add inputs for " : "Inputs for ") + capture_.what,
                              colors::kAccent);
            const std::vector<InputSource>& held = in.chord_so_far();
            std::string so_far;
            for (const InputSource& s : held) so_far += (so_far.empty() ? "" : " + ") + in.describe(capture_.player, s);
            ui.text_center_in(x, w, y + 28,
                              held.empty() ? "Hold them together, then let go" : Ui::elide(so_far + "  (let go to finish)", w - 16),
                              held.empty() ? colors::kDim : colors::kText);
            ui.text_center_in(x, w, y + 44,
                              "Cancels in " + std::to_string(int(std::ceil(std::max(0.0, capture_.timer)))) + "s (Esc, Back or a tap: now)",
                              colors::kDim);
            return;
        }
        ui.text_center_in(x, w, y + 12, (capture_.append ? "Add input for " : "Press input for ") + capture_.what,
                          colors::kAccent);
        ui.text_center_in(x, w, y + 28, "Key, button, trigger, stick or wheel axis", colors::kDim);
        ui.text_center_in(x, w, y + 44,
                          "Cancels in " + std::to_string(int(std::ceil(capture_.timer))) + "s (Esc, Back or a tap: now)",
                          colors::kDim);
    }

    float key_column_x() const { return lay_.val_x + std::floor(lay_.val_w * 0.58f); }

    // Each player's rumble, then the trigger and wheel effects (all players).
    // Cameras: change view's built-in views, then the player's own cameras (race/custom_cameras.h)
    // in rotation order; a camera's row opens its page (camera_page_) to rename, switch, edit,
    // reorder, copy or delete it. The camera editor is a race (make_camera_editor_screen): it needs
    // a disc, and saves the camera itself.
    void build_cameras(App& app) {
        App* a = &app;
        const std::vector<race::CustomCamera> cams = race::load_custom_cameras(app.config());
        if (new_camera_ && race::find_custom_camera(cams, new_camera_)) // a new camera saved: its page
            camera_page_ = std::exchange(new_camera_, 0), select_first_ = true;
        if (camera_page_ && race::find_custom_camera(cams, camera_page_)) {
            build_camera_page(app, cams);
            return;
        }
        camera_page_ = 0;
        heading("Camera button");
        bool gt3_views = to_lower(app.config().get("race", "views").value_or("all")) == "gt3";
        choice("Race views",
               "The camera button cycles bumper, bumper without mirror, chase, far chase, then your enabled cameras "
               "below; GT3: bumper and chase, then yours.",
               {"All four", "GT3 original"}, gt3_views ? 1 : 0, [a](int i) {
                   a->config().set("race", "views", i == 1 ? "gt3" : "all");
                   a->save_config();
               });
        bool shake = to_lower(app.config().get("race", "camera_shake").value_or("on")) != "off";
        toggle("In-car camera shake", "GT3's in-car vibration: grows with tyre slip and speed.", shake, [a](bool v) {
            a->config().set("race", "camera_shake", v ? "on" : "off");
            a->save_config();
        });
        heading("Your cameras");
        for (const race::CustomCamera& c : cams) {
            const int id = c.id;
            if (select_camera_ == id) sel_ = int(rows_.size()), select_camera_ = 0, follow_sel_ = true;
            action(c.name, "Edit this camera, change its position in the list or delete it.",
                   c.enabled ? "Enabled" : "Disabled", [this, id] { open_camera_page(id); });
        }
        const bool disc = app.vfs() != nullptr, room = int(cams.size()) < race::CustomCamera::kMaxCameras;
        Row& add = action("New camera...",
                          !disc  ? "Open a disc first."
                          : room ? "Position a new camera in a paused race. It will follow the built-in views."
                                 : "Camera limit reached.",
                          "", [a, this, cams] {
                              race::CustomCamera c;
                              c.id = race::new_custom_camera_id(cams);
                              c.name = race::new_custom_camera_name(cams);
                              new_camera_ = c.id; // its page once saved
                              a->push(make_camera_editor_screen(*a, std::move(c), true));
                          });
        add.enabled = disc && room;
        Row& in = action("Import cameras...",
                         room ? "Add cameras from a file without replacing your existing cameras." : "Camera limit reached.",
                         "", [a, this] { open_camera_file(*a, true, {}, {}); });
        in.enabled = room && !camera_file_.waiting;
        Row& out = action("Export all cameras...",
                          "Save all custom cameras to a file.", "",
                          [a, this, cams] { open_camera_file(*a, false, cams, "GT3R cameras.ini"); });
        out.enabled = !cams.empty() && !camera_file_.waiting;
    }

    // Export / Import (race/custom_cameras.h camera files) through the platform's file dialogs, as the
    // save page's exports (app/save_dialogs.h): the dialog picks the place; the answer comes back
    // in update() (poll_camera_file) and is said in the description line.
    void open_camera_file(App& app, bool import, std::vector<race::CustomCamera> cams, const std::string& name) {
        if (camera_file_.waiting) return;
        install_save_dialogs(app); // (Settings may open before the game's menus have)
        const menu::flow::FileDialogs& d = menu::flow::file_dialogs();
        if (!d.show || !d.poll) return;
        d.poll(); // (an answer still there from a dialog given up on)
        camera_file_ = {true, import, std::move(cams)};
        d.show(import ? menu::flow::FileDialogs::Kind::OpenCameras : menu::flow::FileDialogs::Kind::ExportCameras, name);
    }

    void poll_camera_file(App& app) {
        if (!camera_file_.waiting) return;
        const menu::flow::FileDialogs& d = menu::flow::file_dialogs();
        std::optional<std::string> path = d.poll ? d.poll() : std::optional<std::string>(std::string());
        if (!path) return;
        camera_file_.waiting = false;
        if (path->empty()) return; // (cancelled)
        const std::string file = d.name ? d.name(*path) : platform::picked_file_name(*path);
        auto count = [](size_t n) { return std::to_string(n) + (n == 1 ? " camera" : " cameras"); };
        note_left_ = 6;
        if (!camera_file_.import) {
            const std::string text = race::export_custom_cameras(camera_file_.cams);
            const bool ok = write_host_file(*path, ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
            note_ = ok ? "Exported " + count(camera_file_.cams.size()) + " to " + file : "Could not save " + file;
            return;
        }
        const std::optional<Bytes> b = read_host_file(*path);
        const std::vector<race::CustomCamera> in =
            b ? race::import_custom_cameras(std::string_view(reinterpret_cast<const char*>(b->data()), b->size()))
              : std::vector<race::CustomCamera>{};
        if (in.empty()) {
            note_ = b ? "No cameras in " + file : "Could not read " + file;
            return;
        }
        std::vector<race::CustomCamera> cams = race::load_custom_cameras(app.config());
        const int added = race::add_custom_cameras(cams, in);
        race::save_custom_cameras(app.config(), cams);
        app.save_config();
        note_ = "Imported " + count(size_t(added)) + " from " + file;
        if (size_t(added) < in.size())
            note_ += " (" + std::to_string(race::CustomCamera::kMaxCameras) + " cameras at most)";
        if (added > 0) select_camera_ = cams[cams.size() - size_t(added)].id, camera_page_ = 0;
    }

    void build_camera_page(App& app, const std::vector<race::CustomCamera>& cams) {
        App* a = &app;
        const size_t i = size_t(std::find_if(cams.begin(), cams.end(), [&](const race::CustomCamera& c) { return c.id == camera_page_; }) -
                                cams.begin());
        const race::CustomCamera c = cams[i];
        auto store = [a](const std::vector<race::CustomCamera>& v) {
            race::save_custom_cameras(a->config(), v);
            a->save_config();
        };
        page_title_ = c.name;
        if (select_first_) sel_ = int(rows_.size()), select_first_ = false, follow_sel_ = true;
        action("Name", "Enter a name for the pause menu and race options.", c.name,
               [a, this, c] { begin_naming(*a, c.id, c.name); })
            .field = true;
        choice("Status", "Enabled cameras follow the built-in views in the order shown here.",
               {"Disabled", "Enabled"}, c.enabled ? 1 : 0, [cams, i, store](int v) {
                   std::vector<race::CustomCamera> n = cams;
                   n[i].enabled = v == 1;
                   store(n);
               });
        const bool disc = app.vfs() != nullptr;
        Row& edit = action("Edit view...",
                           disc ? "Adjust camera position, zoom, field of view, roll and mirror in a paused race."
                                : "Open a disc first.",
                           "", [a, c] { a->push(make_camera_editor_screen(*a, c, false)); });
        edit.enabled = disc;
        info("Order", std::to_string(i + 1) + " of " + std::to_string(cams.size()) + ", after the built-in views");
        Row& up = action("Move earlier", "Move this view earlier in the camera cycle.", "", [cams, i, store] {
                             std::vector<race::CustomCamera> n = cams;
                             std::swap(n[i], n[i - 1]);
                             store(n);
                         });
        up.enabled = i > 0;
        Row& down = action("Move later", "Move this view later in the camera cycle.", "", [cams, i, store] {
            std::vector<race::CustomCamera> n = cams;
            std::swap(n[i], n[i + 1]);
            store(n);
        });
        down.enabled = i + 1 < cams.size();
        Row& copy = action("Duplicate", "Create an editable copy after this camera.", "", [this, cams, i, store] {
            std::vector<race::CustomCamera> n = cams;
            race::CustomCamera k = n[i];
            k.id = race::new_custom_camera_id(n);
            k.name = (k.name + " copy").substr(0, race::CustomCamera::kMaxName);
            n.insert(n.begin() + std::ptrdiff_t(i) + 1, k);
            store(n);
            camera_page_ = k.id, select_first_ = true;
        });
        copy.enabled = int(cams.size()) < race::CustomCamera::kMaxCameras;
        Row& out = action("Export this camera...", "Save this camera to a file.",
                          "", [a, this, c] { open_camera_file(*a, false, {c}, race::camera_file_name(c.name)); });
        out.enabled = !camera_file_.waiting;
        action("Delete", "Removes the camera.", "", [this, cams, i, store] {
            confirm_.text = "Delete the camera \"" + cams[i].name + "\"?";
            confirm_.yes_label = "Delete";
            confirm_.yes = [this, cams, i, store] {
                std::vector<race::CustomCamera> n = cams;
                n.erase(n.begin() + std::ptrdiff_t(i));
                store(n);
                camera_page_ = 0;
                if (!n.empty()) select_camera_ = n[std::min(i, n.size() - 1)].id;
            };
            confirm_.replace = false; // Cancel focused
            confirm_.active = true;
        });
    }

    void open_camera_page(int id) {
        camera_page_ = id, select_first_ = true, focus_tabs_ = false;
        scroll_ = 0;
        press_ = Press{};
    }

    // The performance benchmark's results (app/device_test.cpp): what it measured and what each Automatic setting is now.
    void open_bench_page() { // (at its top, where it says what the benchmark found)
        bench_page_ = true, sel_ = -1, scroll_ = 0, follow_sel_ = false, focus_tabs_ = false, press_ = Press{};
    }
    void close_bench_page() { // (back on the Display tab, its row selected)
        bench_page_ = false, sel_ = -1, scroll_ = 0, follow_sel_ = true, press_ = Press{}, select_bench_ = true;
    }
    void build_bench(App& app) {
        App* a = &app;
        const App::DeviceTestStatus st = app.device_test_status();
        using namespace render::device_test;
        const FileState* recommended = app.device_test_result();
        const FileState* measured = app.device_test_result(Mode::Current);
        page_title_ = "Performance benchmark";
        if (st.running) info("Running", "");
        else if (st.failed || st.stopped) info(st.text, "");
        const bool ready = app.gpu() && app.disc() && !st.running;
        if (!app.disc()) info("Open a disc to run the benchmark", "");
        const auto rate = [](const FileState* f) {
            return f && f->result->stats.frames ? tested_rate(*f->result) : std::string();
        };
        const bool legacy = recommended && !recommended->result->calibrated();
        action("Find recommended settings",
               "Tunes Automatic settings for 60 fps with dynamic resolution on. Your manual choices stay until you "
               "apply the recommendations.",
               legacy ? "Run again to tune resolution" : rate(recommended),
               [a] { a->start_device_test(Mode::Recommend); }).enabled = ready;
        action("Test current settings",
               "Measures the same race with your graphics settings. Saves the result for comparison and leaves "
               "your settings alone.",
               rate(measured), [a] { a->start_device_test(Mode::Current); }).enabled = ready;
        const int overrides = app.device_test_hand_set();
        const bool can_apply = !st.running && overrides > 0;
        const std::string status = st.running ? "Running" : !recommended || legacy ? "Find recommendations first"
                                 : !overrides ? "Already in use"
                                 : std::to_string(overrides) + (overrides == 1 ? " manual choice" : " manual choices");
        const std::string help = can_apply ? "Replaces manual choices for the settings below. Sets 3D resolution to "
                                             "Auto and turns on dynamic resolution."
                                           : status;
        Row& apply = action("Apply recommended settings", help, status, [a] { a->use_device_result(); });
        apply.enabled = can_apply;
        apply.dim = !can_apply;
        if (!recommended && !measured) return;
        info("Graphics", app.device_test_gpu());

        // The tested column is a saved measurement. Editing a setting afterwards must not relabel the old numbers.
        const auto compare = [&](const char* label, const auto& format, const char* key = nullptr) -> Row& {
            const auto show = [&](const FileState* f) { return f ? std::string(format(*f->result)) : std::string("-"); };
            Row& row = info(label, show(recommended));
            row.comparison = show(measured);
            if (key && app.set_by_hand(key)) row.desc = "You chose this setting manually.";
            return row;
        };
        bench_columns_ = int(rows_.size());
        info("Results", legacy ? "Older run" : "Recommended").comparison = "Last test";
        compare("Frame rate", [](const Result& r) {
            if (r.stats.frame_avg <= 0) return std::string("-");
            char b[32];
            std::snprintf(b, sizeof b, "%.1f fps", 1000.0 / r.stats.frame_avg);
            return std::string(b);
        });
        compare("Screen size", [](const Result& r) {
            return r.run.width > 0 ? std::to_string(r.run.width) + " x " + std::to_string(r.run.height) : std::string("-");
        });
        compare("3D resolution", [](const Result& r) { return percent(r.ran_scale); }, "render_scale");
        compare("Dynamic resolution", [](const Result& r) { return !r.run.width ? "-" : r.run.dynamic ? "On" : "Off"; });
        const auto value = [](const Result& r, const char* key) {
            for (const auto& [k, v] : r.values)
                if (k == key) return v;
            return std::string();
        };
        compare("Car reflections", [&](const Result& r) {
            const std::string v = value(r, "car_reflections");
            return v.empty() ? "-" : v == "off" ? "Off" : "On";
        }, "car_reflections");
        compare("Anti-aliasing (MSAA)", [&](const Result& r) {
            const std::string v = value(r, "msaa");
            return v.empty() ? "-" : v == "1" ? "Off" : v + "x";
        }, "msaa");
        compare("Car detail in races", [&](const Result& r) {
            const std::string v = value(r, "car_detail");
            return v.empty() ? "-" : v == "full" ? "Full" : v == "high" ? "High" : "Original";
        }, "car_detail");
        compare("Lighting & shading", [&](const Result& r) {
            const std::string v = value(r, "lighting_shading");
            return v.empty() ? "-" : v == "full" ? "Full" : v == "hdr" ? "HDR & bloom" : "Original";
        }, "lighting_shading");
        Row& rt = compare("Ray tracing", [&](const Result& r) {
            const std::string v = value(r, "ray_tracing");
            if (v.empty()) return "Not tried";
            return v == "full" ? "Full" : v == "standard" ? "Standard" : v == "shadows" ? "Shadows only" : "Off";
        }, "ray_tracing");
        if (recommended && rt.desc.empty()) {
            const Result& r = *recommended->result;
            if (value(r, "ray_tracing").empty()) rt.desc = "Ray tracing needs Vulkan or Metal.";
            else if (r.trials.empty()) rt.desc = "Tried only when the highest settings hold 60 fps.";
            else if (r.trial < 0) rt.desc = "No ray tracing tier held 60 fps.";
        }
        bench_end_ = int(rows_.size());
        if (recommended && !legacy)
            info("Dynamic resolution's lowest on Auto", recommended->result->low_floor ? "35%" : "50%");

        const auto details = [&](const char* title, const FileState* f) {
            if (!f) return;
            heading(title);
            for (const ResultRow& row : measured_rows(*f, "Ray tracing")) {
                if (row.heading) heading(row.label);
                else info(row.label, row.value);
            }
        };
        details("Last test", measured);
        details(legacy ? "Older run" : "Recommended settings", recommended);
    }

    void close_camera_page() {
        select_camera_ = camera_page_;
        camera_page_ = 0;
        scroll_ = 0;
        press_ = Press{};
    }

    // A camera's name: a real keyboard or a pad's letter-by-letter typing (text_field_event), our
    // keyboard in a headset or on a phone or tablet (use_game_keyboard).
    void begin_naming(App& app, int id, const std::string& name) {
        naming_.active = true;
        naming_.id = id;
        naming_.text = name;
        naming_.blink = 0;
        const bool ours = use_game_keyboard(app);
        start_text_input(app.window(), ours);
        if (ours) naming_.keyboard.open("Camera name", "OK", false);
    }

    void end_naming(App& app, bool keep) {
        naming_.active = false;
        naming_.keyboard.close();
        stop_text_input(app.window());
        app.menu().suppress(); // the keys typed are no menu input
        std::string name(trim(naming_.text));
        if (name.size() > race::CustomCamera::kMaxName) name.resize(race::CustomCamera::kMaxName);
        if (!keep || name.empty()) return;
        std::vector<race::CustomCamera> cams = race::load_custom_cameras(app.config());
        for (race::CustomCamera& c : cams)
            if (c.id == naming_.id) c.name = name;
        race::save_custom_cameras(app.config(), cams);
        app.save_config();
    }

    void name_event(App& app, const SDL_Event& e) {
        const bool keyboard = naming_.keyboard.is_open();
        const std::string before = naming_.text;
        float x = 0, y = 0;
        if (keyboard) {
            naming_.pointer.event(e);
            // A real keyboard's letters only type (W is also Cross, Space Circle, ...); the arrows move between the keys.
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.key != SDLK_UP && e.key.key != SDLK_DOWN && e.key.key != SDLK_LEFT &&
                e.key.key != SDLK_RIGHT)
                app.menu().suppress();
        } else if (pointer_down(e, x, y)) { // the box's buttons; a tap on the field brings a phone's keyboard back
            if (naming_.ok.contains(x, y)) end_naming(app, true);
            else if (naming_.cancel.contains(x, y)) end_naming(app, false);
            else if (!naming_.text.empty() && naming_.clear.contains(x, y)) naming_.text.clear(), naming_.blink = 0;
            else if (naming_.field.contains(x, y))
                if (SDL_Window* w = app.window()) SDL_StartTextInput(w);
            return;
        }
        if (const TextKeyboard::Result r = text_field_event(e, naming_.text, !keyboard); r != TextKeyboard::Result::None)
            end_naming(app, r == TextKeyboard::Result::Done);
        if (naming_.text.size() > race::CustomCamera::kMaxName) naming_.text.resize(race::CustomCamera::kMaxName);
        if (naming_.text != before) naming_.blink = 0; // (the caret stays on while typing)
    }

    // The name's box: a text field with its caret from the start, Clear, Cancel and OK. On a touch
    // screen at the top, clear of the screen keyboard.
    void draw_naming(Ui& ui) {
        Naming& n = naming_;
        if (n.keyboard.is_open()) {
            n.keyboard.draw(ui, n.text);
            return;
        }
        const bool touch = ui.touch();
        const UiRect& S = ui.safe();
        const float fh = touch ? 34.0f : 22.0f, bh = touch ? 32.0f : 20.0f;
        const float w = std::min(touch ? 480.0f : 420.0f, S.w - 24), h = 28 + fh + 10 + bh + 12 + (touch ? 0.0f : 14.0f);
        const float x = std::floor(S.x + (S.w - w) / 2), y = touch ? S.y + 12 : std::floor((ui.height() - h) / 2 - 16);
        ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 120});
        ui.fill_round(x, y, w, h, 6, colors::kPanel);
        ui.frame_round(x, y, w, h, 6, 1, colors::kAccent);
        ui.text(x + 12, y + 10, "Camera name", colors::kAccent);
        n.field = {x + 12, y + 26, w - 24, fh};
        ui.fill_round(n.field.x, n.field.y, n.field.w, n.field.h, 4, colors::kBackground);
        ui.frame_round(n.field.x, n.field.y, n.field.w, n.field.h, 4, 1.5f, colors::kAccent);
        // Clear, inside the field's end.
        const float cw = std::ceil(Ui::text_width("Clear")) + (touch ? 20 : 14);
        n.clear = {n.field.right() - cw - 3, n.field.y + 3, cw, n.field.h - 6};
        if (!n.text.empty()) ui.button(n.clear, "Clear", false, false);
        // The text with its end in view, and the caret after it (blinking once a second).
        const float room = n.field.w - 16 - (n.text.empty() ? 0 : cw + 6);
        std::string shown = n.text;
        for (size_t from = 0; Ui::text_width(shown) > room - 4 && from < n.text.size();) shown = "..." + n.text.substr(++from);
        const float tx = n.field.x + 8, ty = std::floor(n.field.y + (n.field.h - Ui::kChar) / 2);
        ui.text(tx, ty, shown, colors::kText);
        if (std::fmod(n.blink, 1.0) < 0.6) ui.fill(tx + std::ceil(Ui::text_width(shown)) + 1, n.field.y + 4, 1.5f, n.field.h - 8, colors::kAccent);
        // Cancel and OK under it, on the right.
        const float bw = touch ? 110.0f : 90.0f, by = n.field.bottom() + 10;
        n.ok = {x + w - 12 - bw, by, bw, bh};
        n.cancel = {n.ok.x - 8 - bw, by, bw, bh};
        ui.button(n.cancel, "Cancel", false, false);
        ui.button(n.ok, "OK", false, false, true);
        if (!touch)
            ui.text(x + 12, by + bh + 6,
                    Ui::clip(Ui::prompts_keyboard() ? "{Cross|Return}: OK    {Circle|Escape}: cancel"
                                                    : "{Up/Down}: letter    {Right}: add    {Left}: delete    {Cross}: OK    {Circle}: cancel",
                             w - 24),
                    colors::kDim);
    }

    void build_ffb(App& app) {
        App* a = &app;
        InputManager& in = app.input();
        for (int p = 0; p < InputManager::kMaxPlayers; ++p) {
            heading(p == 0 ? "Player 1" : "Player 2 (split screen)");
            {
                // Auto shows what it plays.
                static const char* const kModes[] = {"auto", "modern", "gt3"};
                const std::string& mode = in.rumble_mode(p);
                const int midx = mode == "modern" ? 1 : mode == "gt3" ? 2 : 0;
                choice("Rumble",
                       "Modern: both grips, hits and off-road stronger in the left, curbs, wheelspin, slides and "
                       "locked wheels in the right. GT3 original: GT3's own rumble, which most controllers play "
                       "much stronger than a DualShock 2.",
                       {"Auto: Modern", "Modern", "GT3 original"}, midx, [a, p](int i) {
                           a->input().set_rumble_mode(p, kModes[i]);
                           a->save_config();
                       });
            }
            slider("Rumble strength",
                   "How strongly this player's controller rumbles (100% = default, 0% = off, up to 200%). "
                   "Trigger effects and wheel force feedback stay on.",
                   in.rumble_strength(p), 0, InputManager::kRumbleStrengthMax, 0.05f, percent(in.rumble_strength(p)),
                   [a, p](float v) {
                       a->input().set_rumble_strength(p, v);
                       a->save_config();
                   });
            if (p == 0 && InputManager::phone_vibration_available())
                toggle("Phone vibration",
                       "Rumble on this device's own motor when the controls in use have none (built-in controls, "
                       "touch). A controller with rumble always rumbles itself.",
                       in.phone_vibration(), [a](bool v) {
                           a->input().set_phone_vibration(v);
                           a->save_config();
                       });
            action("Test rumble", "Rumbles this player's controller for half a second at the strength above.", "", [this, p] {
                rumble_player_ = p;
                rumble_left_ = 0.5;
            });
        }
        heading("Triggers and wheels");
        ForceFeedbackConfig c = app.input().ffb_config();
        auto apply = [a](const ForceFeedbackConfig& n) {
            a->input().set_ffb_config(n);
            a->save_config();
        };
        toggle("Force feedback", "Master switch for trigger effects and wheel forces.", c.enabled, [apply, c](bool v) {
            ForceFeedbackConfig n = c;
            n.enabled = v;
            apply(n);
        });
        size_t base = rows_.size();
        toggle("Trigger effects", "DualSense brake resistance, ABS pulse and edge-of-grip buzz; Xbox impulse triggers.", c.triggers,
                          [apply, c](bool v) {
                              ForceFeedbackConfig n = c;
                              n.triggers = v;
                              apply(n);
                          });
        slider("Trigger resistance", "The brake trigger: how hard a DualSense's pushes back, how strongly an Xbox pad's throbs.",
                          c.trigger_force, 0, 1, 0.05f, percent(c.trigger_force), [apply, c](float v) {
                              ForceFeedbackConfig n = c;
                              n.trigger_force = v;
                              apply(n);
                          });
        slider("Throttle buzz", "How strongly the throttle trigger buzzes at the edge of grip (0: not at all).",
                          c.throttle_buzz, 0, 1, 0.05f, percent(c.throttle_buzz), [apply, c](float v) {
                              ForceFeedbackConfig n = c;
                              n.throttle_buzz = v;
                              apply(n);
                          });
        toggle("Wheel force feedback", "Steering force and centring spring on force-feedback wheels.", c.wheel,
                          [apply, c](bool v) {
                              ForceFeedbackConfig n = c;
                              n.wheel = v;
                              apply(n);
                          });
        static const char* const kWheelModes[] = {"auto", "modern", "gt3"};
        const int wheel_mode = c.wheel_mode == "gt3" ? 2 : c.wheel_mode == "modern" ? 1 : 0;
        choice("Wheel force",
               "Modern: GT3's steering force with a spring that firms up with speed, a kick on impacts and a wheel "
               "that goes light in understeer. GT3 original: GT3's force alone, over a plain spring.",
               {"Auto: Modern", "Modern", "GT3 original"}, wheel_mode, [apply, c](int i) {
                   ForceFeedbackConfig n = c;
                   n.wheel_mode = kWheelModes[i];
                   apply(n);
               });
        slider("Wheel strength", "Overall wheel force (100% = default, up to 200%).", c.strength, 0, 2, 0.05f,
                          percent(c.strength), [apply, c](float v) {
                              ForceFeedbackConfig n = c;
                              n.strength = v;
                              apply(n);
                          });
        slider("Steering force", "The force from the road and the tyres, 0% for the spring alone.", c.steering, 0, 1,
                          0.05f, percent(c.steering), [apply, c](float v) {
                              ForceFeedbackConfig n = c;
                              n.steering = v;
                              apply(n);
                          });
        slider("Centring spring",
               c.gt3_wheel() ? "A plain spring at every speed, as a wheel's own (GT3 sends none), 0% for the force alone."
                             : "Self-centring spring of the wheel at speed, 0% for the force alone.",
               c.spring, 0, 1, 0.05f, percent(c.spring), [apply, c](float v) {
                   ForceFeedbackConfig n = c;
                   n.spring = v;
                   apply(n);
               });
        slider("Understeer lightening", "How much lighter the wheel goes when the front tyres stop turning the car.",
                          c.understeer, 0, 1, 0.05f, percent(c.understeer), [apply, c](float v) {
                              ForceFeedbackConfig n = c;
                              n.understeer = v;
                              apply(n);
                          });
        toggle("Invert wheel force", "Flip the steering force if your wheel pulls the wrong way.", c.invert,
                          [apply, c](bool v) {
                              ForceFeedbackConfig n = c;
                              n.invert = v;
                              apply(n);
                          });
        // base+0 triggers, +1 resistance, +2 throttle buzz, +3 wheel, +4 mode, +5 strength, +6 steering, +7 spring,
        // +8 understeer, +9 invert.
        for (size_t i = base; i < base + 10; ++i) rows_[i].enabled = c.enabled;
        if (!c.triggers) rows_[base + 1].enabled = rows_[base + 2].enabled = false;
        if (!c.wheel)
            for (size_t i = base + 4; i < base + 10; ++i) rows_[i].enabled = false;
        if (c.gt3_wheel()) rows_[base + 8].enabled = false;
        info("Device (player 1)", app.input().device_name(0),
             "Effects are felt while driving.");
    }

    void build_touch(App& app) {
        App* a = &app;
        TouchConfig c = app.touch().controls().config();
        auto apply = [a](const TouchConfig& n) {
            a->touch().controls().configure(n);
            a->save_config();
        };
        bool desktop = touch_hidden();
        if (desktop) info("On this computer", "Only used with a touchscreen");
        add(Row::Kind::Preview, "Preview", "");
        size_t first = rows_.size();
        const bool custom = c.customized(TouchLayout::Driving) || c.customized(TouchLayout::Menu);
        action("Customize layout...", "Drag each control where you want it, resize it with a pinch or +/-, or hide it.",
               custom ? "Custom" : "Default", [a, this] { a->push(make_touch_editor_screen(exit_to_game())); });
        choice("On-screen controls", "Auto: shown after a touch, hidden on pad or keyboard input.",
               {"Auto", "Always", "Off"}, int(c.mode), [apply, c](int i) {
                   TouchConfig n = c;
                   n.mode = TouchConfig::Mode(i);
                   apply(n);
               });
        choice("Steering", "Drag: finger on the left half. Tilt: turn the device. Buttons: hold left / right (D-pad).",
               {"Drag", "Tilt", "Buttons"}, int(c.steering),
               [apply, c](int i) {
                   TouchConfig n = c;
                   n.steering = TouchConfig::Steering(i);
                   apply(n);
               });
        choice("Pedals", "Use touch position, touch pressure or full input for braking and acceleration.",
               {"Touch position", "Touch pressure", "Full input"}, int(c.pedals), [apply, c](int i) {
                   TouchConfig n = c;
                   n.pedals = TouchConfig::Pedals(i);
                   apply(n);
               });
        slider("Pedal minimum", "Pressure at the bottom of a pedal (position mode).", c.pedal_min, 0, 1, 0.05f,
               percent(c.pedal_min), [apply, c](float v) {
                   TouchConfig n = c;
                   n.pedal_min = v;
                   apply(n);
               });
        slider("Steering range", "Drag distance for full lock, as a share of the screen width.", c.steer_range, 0.03f,
               0.5f, 0.01f, percent(c.steer_range), [apply, c](float v) {
                   TouchConfig n = c;
                   n.steer_range = v;
                   apply(n);
               });
        toggle("Look around", "Drag sideways on the open screen, away from the controls, to turn the camera; "
                              "drag farther to look behind. Let go and it turns back.",
               c.look, [apply, c](bool v) {
                   TouchConfig n = c;
                   n.look = v;
                   apply(n);
               });
        slider("Tilt range", "Tilt steering: roll the device this far for full lock.", c.tilt_range, 10, 90,
               1.0f, std::to_string(int(std::lround(c.tilt_range))) + " deg", [apply, c](float v) {
                   TouchConfig n = c;
                   n.tilt_range = v;
                   apply(n);
               });
        slider("Tilt deadzone", "Tilt steering ignores this much turn around the centre.", c.tilt_deadzone, 0, 0.5f,
               0.01f, percent(c.tilt_deadzone), [apply, c](float v) {
                   TouchConfig n = c;
                   n.tilt_deadzone = v;
                   apply(n);
               });
        slider("Opacity", "How solid the on-screen controls are drawn.", c.opacity, 0.05f, 1, 0.05f, percent(c.opacity),
               [apply, c](float v) {
                   TouchConfig n = c;
                   n.opacity = v;
                   apply(n);
               });
        slider("Size", "Size of the on-screen controls.", c.size, 0.6f, 1.6f, 0.05f, percent(c.size),
               [apply, c](float v) {
                   TouchConfig n = c;
                   n.size = v;
                   apply(n);
               });
        toggle("Left-handed", "Mirror the layout: pedals on the left, steering on the right.", c.left_handed,
               [apply, c](bool v) {
                   TouchConfig n = c;
                   n.left_handed = v;
                   apply(n);
               });
        if (desktop)
            for (size_t i = first; i < rows_.size(); ++i) rows_[i].dim = true;
    }

    // The Disc & saves page's slow answers, found once per disc and visit: its rows are built on every
    // event and frame (reading the disc's program each time froze the page: issue 235), and a drive
    // that is not connected can take seconds to say a file is missing.
    struct DiscView {
        const Disc* disc = nullptr;
        std::vector<std::string> library; // App::recent_discs() as of the last look
        bool stale = true;                // look again (another page, back in the foreground)
        std::string physics, physics_desc;
        std::vector<char> there; // per library image: found
        std::vector<std::optional<platform::DiscRecord>> records;
    } disc_view_;

    void look_at_discs(App& app) {
        DiscView& v = disc_view_;
        std::vector<std::string> library = app.recent_discs();
        if (!v.stale && v.disc == app.disc() && v.library == library) return;
        v.stale = false;
        v.disc = app.disc();
        v.library = std::move(library);
        v.there.clear(), v.records.clear();
        for (const std::string& p : v.library) v.there.push_back(disc_available(p)), v.records.push_back(app.disc_record(p));
        v.physics.clear(), v.physics_desc.clear();
        if (!app.disc()) return;
        // The race physics (race_physics: the disc's own, or GT3's standing in for a program it does not know).
        std::string why;
        if (const auto exact = race::exact_program_data(*app.vfs(), &why); !exact) {
            v.physics = "Unavailable", v.physics_desc = "Could not read the game program. See the log for details.";
        } else if (const race::RacePhysics how = race::race_physics(*exact); how.own && exact->changed()) {
            v.physics = std::string(race::race_core_name(how.core)) + " (modified)";
            v.physics_desc = "Offline races use the modified physics values from this disc. Online races and demos "
                             "use the original Gran Turismo 3 values.";
        } else if (how.own) {
            v.physics = race::race_core_name(how.core);
        } else {
            v.physics = std::string(race::race_core_name(how.core)) + " (fallback)";
            v.physics_desc = "This disc uses an unsupported physics model. Races use Gran Turismo 3 physics instead.";
        }
    }

    void build_disc(App& app) {
        App* a = &app;
        IniDocument& cfg = app.config();
        look_at_discs(app);
        std::string current = app.disc() ? cfg.get("game", "disc").value_or("") : "";
        if (app.disc()) {
            const DiscInfo& d = app.disc()->info();
            info("Current disc", d.description);
            info("Disc ID", short_serial(d.serial) + "  v" + d.version + "  " + region_name(d.region));
            if (!d.problem.empty()) info("Disc status", "Missing data");
            else if (d.modified) info("Disc status", "Modified release");
            else if (d.verified) info("Disc status", "Known release");
            else if (d.reported) info("Disc status", "Reported working");
            else if (d.data.game == GameKind::Concept && concept_release(d.serial))
                info("Disc status", "Recognized by disc ID");
            else info("Disc status", "Unknown release");
            if (d.key != region_key(d.region))
                info("Saves and replays", "Separate (" + d.key + ")",
                     "This disc has separate saves, replays and mod settings. Find the files in saves/" + d.key +
                         " and replays/" + d.key + ".");
            info("Race physics", disc_view_.physics, disc_view_.physics_desc);
            info("File name", platform::disc_file_name(current), "");
        } else {
            info("Current disc", "None");
        }
        // Info rows cannot receive focus. Show the size warning on the first action as well.
        const bool incomplete = app.disc() && !app.disc()->info().problem.empty();
        action("Open disc image",
               incomplete ? app.disc()->info().problem : "Choose an ISO or CHD file to open it and add it to your disc library.",
               "", [a] { a->show_open_dialog(); });
        if (!app.last_error().empty() && !app.failed_disc_path().empty())
            info("Last error", app.last_error(), elide_middle(app.failed_disc_path(), 77));

        build_saves(app);

        const DiscView& v = disc_view_;
        if (!v.library.empty()) heading("Disc library");
        for (size_t i = 0; i < v.library.size(); ++i) {
            const std::string& p = v.library[i];
            bool is_current = !current.empty() && platform::same_disc_path(p, current);
            bool ok = v.there[i];
            // What it is, as of when it was last opened (none yet for images from before the library).
            const std::optional<platform::DiscRecord>& rec = v.records[i];
            const std::string what = rec ? platform::disc_record_label(*rec) : std::string();
            const std::string where =
                (rec && !rec->description.empty() ? rec->description + (rec->modified ? ", modified" : "") + ": " : "") +
                elide_middle(p, 72) + ". ";
            Row& r = action(platform::disc_file_name(p),
                            where + (is_current ? "Current disc. {Square}: remove from library."
                                     : ok       ? "{Cross}: switch discs and return to the title screen. {Square}: remove from library."
                                                : "File not found. Check the drive or press {Square} to remove the entry."),
                            is_current ? "In use" : !ok ? "Missing" : what, [a, p, is_current] {
                                if (!is_current) a->request_disc(p);
                            });
            r.enabled = ok;
            r.dim = is_current;
            r.remove = [a, p] { a->forget_recent_disc(p); };
        }
    }

    // The game as a whole: language and units, GT Mode's new cars, two players, updates and online, startup.
    // Expert mode (ours): [game] expert_mode = on switches it on (game::expert_mode); the rules are the loaded GT Mode
    // game's own (GameState::expert), kept in its save. GT Mode's race entry pages, home and new game open Settings here
    // (make_settings_screen's focus kSettingsFocusExpert).
    void build_expert(App& app) {
        App* a = &app;
        heading("Expert mode");
        expert_row_ = int(rows_.size());
        toggle("Expert mode",
               "Your own rules for GT Mode and arcade Single Race: race length, tire wear, opponents, catch-up and grid "
               "shuffle. Each game keeps its own, set below for the game you are playing, and shows them before its "
               "races. Off: every game plays as the original.",
               game::expert_mode(), [a](bool v) {
                   game::set_expert_mode(v);
                   if (v) a->config().set("game", "expert_mode", "on");
                   else a->config().remove("game", "expert_mode");
                   a->save_config();
               });
        if (!game::expert_mode()) return;
        game::GtModeSession* gs = game::gt_mode_session();
        if (!gs) return; // (the rules are the loaded game's: none to show until GT Mode has one)
        const game::ExpertRules x = gs->gt().state().expert.valid();
        auto set = [gs](auto edit) {
            game::ExpertRules r = gs->gt().state().expert.valid();
            edit(r);
            gs->gt().state().expert = r;
            std::string err;
            if (!gs->save(&err)) LOG_WARN("Settings: Expert mode: the game was not saved: %s", err.c_str());
        };
        static const int kLapsX[] = {1, 2, 4, 8};
        choice("Race length",
               "Multiplies the laps of GT Mode and arcade races. Endurance races keep theirs, as do license tests, machine "
               "tests and time trials.",
               {"Default", "2x", "4x", "8x"}, x.laps_x == 8 ? 3 : x.laps_x == 4 ? 2 : x.laps_x == 2 ? 1 : 0,
               [set](int i) { set([i](game::ExpertRules& r) { r.laps_x = kLapsX[i]; }); });
        choice("Tire wear",
               "Tires wear in every GT Mode and arcade race, this many times faster than the event's own. Endurance races and "
               "dirt keep theirs. Default: as each event was designed.",
               {"Default", "1x", "2x", "3x", "4x"}, x.wear_x,
               [set](int i) { set([i](game::ExpertRules& r) { r.wear_x = i; }); });
        std::vector<std::string> counts{"Default"};
        for (int n = 6; n <= 31; ++n) counts.push_back(std::to_string(n));
        choice("Opponents",
               "Races run this many opponents; cars repeat when the event has fewer. Dirt races keep their own, the course's "
               "grid can hold fewer, and a championship keeps the field it started with.",
               counts, x.opponents == 0 ? 0 : std::clamp(x.opponents - 5, 1, 26),
               [set](int i) { set([i](game::ExpertRules& r) { r.opponents = i == 0 ? 0 : i + 5; }); });
        choice("Catch-up",
               "Cars far ahead slow down and cars far behind speed up. Off: no catch-up in GT Mode and arcade races.",
               {"Default", "Off"}, x.catch_up ? 0 : 1,
               [set](int i) { set([i](game::ExpertRules& r) { r.catch_up = i == 0; }); });
        choice("Grid shuffle",
               "The starting grid is drawn at random, and you start near the back. A free practice's classification "
               "still decides the grid. Default: each race's own grid.",
               {"Default", "On"}, x.shuffle_grid ? 1 : 0,
               [set](int i) { set([i](game::ExpertRules& r) { r.shuffle_grid = i == 1; }); });
    }

    void build_general(App& app) {
        App* a = &app;
        // PAL: the language chosen at the first start; the other discs have one.
        if (!app.vfs()) {
            info("Language", "No disc", "The disc's language: menus, race screens and units follow it.");
        } else if (const std::vector<Language> langs = app.vfs()->region().languages(); langs.size() > 1) {
            std::vector<std::string> names;
            int cur = 0;
            for (size_t i = 0; i < langs.size(); ++i) {
                names.push_back(text::language_name(langs[i]));
                if (langs[i] == app.vfs()->language()) cur = int(i);
            }
            choice("Language", "Menus, race screens and units follow it.", names, cur, [a, langs](int i) {
                a->set_language(text::language_code(langs[size_t(i)]));
            });
        } else {
            info("Language", text::language_name(app.vfs()->language()),
                 "This disc has one language. Menus, race screens and units follow it.");
        }
        // [race] units: the disc's own (its language's: mph on the North American disc, km/h on
        // the European and Japanese ones) unless one is picked; menus and races follow it.
        const std::optional<bool> unit = speed_unit();
        std::string disc_unit = "Disc default";
        if (app.vfs()) disc_unit += language_units(app.vfs()->language()).mph ? " (mph)" : " (km/h)";
        choice("Speed units",
               "Speeds in races and menus; distances follow (miles or km). Disc default: mph on the North "
               "American disc, km/h on the European and Japanese ones.",
               {disc_unit, "km/h", "mph"}, unit ? (*unit ? 2 : 1) : 0, [a](int i) {
                   if (i == 0) a->config().remove("race", "units");
                   else a->config().set("race", "units", i == 2 ? "mph" : "kmh");
                   set_speed_unit(i == 0 ? std::nullopt : std::optional<bool>(i == 2));
                   a->save_config();
               });

        build_expert(app);

        // [game] new_car_asm / new_car_tcs = off (absent: stock): the levels of cars joining the GT Mode
        // garage (game::NewCarAids).
        heading("New cars");
        const game::NewCarAids aids = game::new_car_aids();
        auto set_aid = [a](bool asm_row, bool off) {
            game::NewCarAids n = game::new_car_aids();
            (asm_row ? n.asm_off : n.tcs_off) = off;
            game::set_new_car_aids(n);
            const char* key = asm_row ? "new_car_asm" : "new_car_tcs";
            if (off) a->config().set("game", key, "off");
            else a->config().remove("game", key);
            a->save_config();
        };
        choice("ASM",
               "The ASM of cars you buy or win in GT Mode. Stock: the level the car comes with. Off: Level 0 on "
               "the car's Setting page. The car still counts as a normal car in events.",
               {"Stock", "Off"}, aids.asm_off ? 1 : 0, [set_aid](int i) { set_aid(true, i == 1); });
        choice("TCS",
               "The TCS of cars you buy or win in GT Mode. Stock: the level the car comes with. Off: Level 0 on "
               "the car's Setting page, which turns it off. The car still counts as a normal car in events.",
               {"Stock", "Off"}, aids.tcs_off ? 1 : 0, [set_aid](int i) { set_aid(false, i == 1); });

        // [race] split = auto | horizontal | vertical (RaceScreen::split_horizontal).
        heading("Two players");
        static const char* const kSplits[] = {"auto", "horizontal", "vertical"};
        const std::string split = to_lower(app.config().get("race", "split").value_or("auto"));
        choice("Split screen",
               "How a two-player race shares the screen. As GT3: top and bottom, or side by side when GT3's "
               "Options menu sets the screen to 16:9.",
               {"As GT3", "Top and bottom", "Side by side"}, split == "horizontal" ? 1 : split == "vertical" ? 2 : 0,
               [a](int i) {
                   if (i == 0) a->config().remove("race", "split");
                   else a->config().set("race", "split", kSplits[i]);
                   a->save_config();
               });

        // The update check (app/updates.h) and the relay server it asks.
        Updates& up = updates();
        heading("Updates");
        // Under a launcher that installs updates (RECOMPLAUNCHER=1) the check only says whether online play
        // needs a newer version: no Download update or Release notes (the player updates in the launcher).
        const bool launcher = up.launcher();
        toggle(launcher ? "Online version check" : "Check for updates at startup",
               launcher ? "Send your game version and platform to the relay server at startup to check online compatibility. "
                          "Your launcher installs updates."
                        : "Send your game version and platform to the relay server at startup to check for updates. "
                          "You can also select Check now.",
               up.enabled(app), [a](bool v) { updates().set_enabled(*a, v); });
        action("Check now",
               launcher ? "Check the minimum version needed for online play."
                        : "Check for updates now.",
               up.status_text(), [a] { updates().check_now(*a); });
        info("Installed version", net::this_game_version().to_string());
        info("Latest version", (up.latest().known() ? up.latest().number() : std::string("Unknown")) +
                                   (up.checked().empty() ? "" : "  (as of " + up.checked() + ")"));
        // Sessions through the relay server need it; offline play and Host / Join by address never do.
        info("Minimum version for online play", up.min_online().known() ? up.min_online().number()
                                                                      : up.checked().empty() ? "Unknown" : "None");
        if (!launcher) {
            net::UpdateLinks links = up.links();
            const bool due = up.prompt() != net::UpdatePrompt::None;
            Row& dl = action("Download update",
                             due ? "View the available update." : "Select Check now to look for updates.",
                             due ? "Version " + net::prompt_version(up.latest(), up.min_online()).number()
                                 : up.latest().known() ? "Up to date" : "Unavailable",
                             [] { updates().open_dialog(); });
            dl.enabled = due;
            Row& notes = action("Release notes", links.notes.empty() ? "Release notes are unavailable." : links.notes,
                                links.notes.empty() ? "Unavailable" : "", [] { updates().open_notes(); });
            notes.enabled = !links.notes.empty();
        }
        if (Presence::supported()) { // app/presence.h
            heading("Discord");
            toggle("Show what you're playing",
                   "Your Discord profile shows GT3 Revisited with the mode, course, car and lap, through the Discord "
                   "app on this computer. Nothing is sent when Discord is closed.",
                   discord_status().enabled(app), [a](bool v) { discord_status().set_enabled(*a, v); });
            toggle("Show the join code",
                   "In an online battle through a relay server, your Discord status also shows the session code, so "
                   "friends can join you with it.",
                   discord_status().show_join_code(app), [a](bool v) { discord_status().set_show_join_code(*a, v); });
            info("Discord", discord_status().status_text());
        }
        heading("Online battle");
        {
            const std::string v = to_lower(app.config().get("online", "liveries").value_or("ask"));
            choice("Other players' liveries",
                   "The liveries other players' cars wear in online battles: Download shows them (each is checked, "
                   "then kept with your liveries), Ask asks about each one first, Off shows those cars in the "
                   "livery's paint.",
                   {"Download", "Ask", "Off"}, v == "show" ? 0 : v == "off" ? 2 : 1, [a](int i) {
                       a->config().set("online", "liveries", i == 1 ? "ask" : i == 2 ? "off" : "show");
                       a->save_config();
                   });
        }
        std::string server = app.config().get("online", "server").value_or(kDefaultServer);
        info("Relay server", server.empty() ? kDefaultServer : server,
             "Change it in the online lobby (Relay server). The update check asks the same server.");

        heading("Startup");
        bool hub = to_lower(app.config().get("app", "start").value_or("")) == "hub";
        choice("Start in", "Game: opening movie and title menu. Developer options: the tools list.",
               {"Game", "Developer options"}, hub ? 1 : 0, [a](int i) {
                   a->config().set("app", "start", i ? "hub" : "game");
                   a->save_config();
               });
        info("Settings file", app.data_dir() + "config.ini");
        build_about();
    }

    // Where the game comes from (base/build_info.h). A fork's build names its own repository, then the project's.
    void build_about() {
        const SourceInfo& src = build_info().source;
        heading("About");
        info("Made by", src.made_by());
        auto page = [this](const char* label, const std::string& address) {
            const std::string url = "https://" + address;
            action(label, "Opens " + url + " in your browser.", address, [url] { open_web_page(url); });
        };
        if (src.fork()) page("This version", src.repository);
        page(src.fork() ? "Based on" : "Project page", src.upstream);
    }

    // --- behaviour ---------------------------------------------------------

    static bool touch_hidden() { return !platform::is_mobile(); }

    int first_selectable() const {
        for (size_t i = 0; i < rows_.size(); ++i)
            if (rows_[i].selectable()) return int(i);
        return -1;
    }

    // A benchmark page can end with several screenfuls of results. A pad or keyboard must be able to scroll
    // through those rows without making them clickable.
    bool can_focus(const Row& row) const { return row.selectable() || (bench_page_ && row.kind == Row::Kind::Info); }

    void move(int dir) {
        if (focus_tabs_) {
            if (dir > 0) {
                focus_tabs_ = false;
                sel_ = first_selectable();
            }
            return;
        }
        int n = int(rows_.size());
        for (int i = sel_ + dir; i >= 0 && i < n; i += dir)
            if (can_focus(rows_[i])) {
                sel_ = i;
                return;
            }
        if (dir < 0 && !sub_page()) {
            focus_tabs_ = true; // up past the first option: the tab bar
            scroll_ = 0;
        }
    }

    void switch_tab(App& app, int d) {
        if (tab_ == kAudio) stop_preview(app);
        tab_ = (tab_ + d + kTabCount) % kTabCount;
        camera_page_ = select_camera_ = 0;
        bench_page_ = false;
        sel_ = -1;
        scroll_ = 0;
        follow_sel_ = true;
        dragging_ = -1;
        press_ = Press{};
        disc_view_.stale = true;
        build(app);
    }

    void leave(App& app) { stop_preview(app); }

    void start_preview(App& app) {
        if (!app.vfs() || app.audio().music_playing()) return;
        AudioEngine& au = app.audio();
        // The menu music at its own level, so the Music slider is heard as in the menus.
        if (au.play_sequence(*app.vfs(), std::string("gtmenu01"), bgm::kMenuVolume) ||
            au.play_sequence(*app.vfs(), 0, bgm::kMenuVolume))
            preview_ = true;
    }

    void stop_preview(App& app) {
        if (!preview_) return;
        app.audio().stop_music();
        preview_ = false;
    }

    void play_se(App& app, const char* name) {
        if (!app.vfs()) return;
        if (!se_tried_) {
            se_tried_ = true;
            sounds_.load(*app.vfs());
        }
        sounds_.play(app.audio().voices(), name);
    }

    // Opened from the game's menus (make_settings_screen's to_game), back goes to the game, from
    // the screens opened here too: they pop themselves, then this closes Settings.
    // A sub-page (a camera's, the benchmark's results): back is one step, to the page it came from.
    bool sub_page() const { return (tab_ == kCameras && camera_page_) || (tab_ == kDisplay && bench_page_); }
    bool close_sub_page() {
        if (tab_ == kCameras && camera_page_) close_camera_page();
        else if (tab_ == kDisplay && bench_page_) close_bench_page();
        else return false;
        return true;
    }
    const char* back_label() const {
        return tab_ == kCameras && camera_page_ ? "< All cameras"
               : tab_ == kDisplay && bench_page_ ? "< Display"
               : to_game_                        ? "< Back to game"
                                                 : "< Back";
    }
    std::function<void(App&)> exit_to_game() {
        if (!to_game_) return {};
        return [this](App& app) {
            leave(app);
            app.pop();
        };
    }
    std::string footer_hint() const {
        const std::string back = tab_ == kCameras && camera_page_ ? "    {Triangle}: back to all cameras"
                                 : tab_ == kDisplay && bench_page_ ? "    {Triangle}: back to Display"
                                 : to_game_                        ? "    {Triangle}: back to game"
                                                                   : "    {Triangle}: back";
        if (sel_ < 0 || sel_ >= int(rows_.size()) || focus_tabs_) return "{Left/Right}: section" + back;
        const Row& r = rows_[sel_];
        if (bench_page_ && (r.kind == Row::Kind::Info || !r.enabled)) return "{Up/Down}: scroll" + back;
        switch (r.kind) {
        case Row::Kind::Toggle: return "{Left/Right}: switch" + back;
        case Row::Kind::Choice: return "{Left/Right}: change" + back;
        case Row::Kind::Slider: return "{Left/Right}: adjust (or drag)" + back;
        case Row::Kind::Binding:
            return r.enabled ? "{Cross}: rebind  {Square}: add  {Select|Delete}: clear  {Left/Right}: column" + back : back.substr(4);
        default:
            if (r.field) return "{Cross}: rename" + back;
            return (r.remove ? "{Cross}: open    {Square}: remove" : "{Cross}: open") + back;
        }
    }

    void draw_row(App& app, Ui& ui, const Row& r, float y, float h, bool selected, bool pressed) {
        const UiRect& S = ui.safe();
        const bool touch = ui.touch();
        const float ty = std::floor(y + (h - Ui::kChar) / 2), cy = y + h / 2;
        const float x0 = S.x + 6, x1 = S.right() - 8;
        if (r.kind == Row::Kind::Heading) {
            float hy = std::floor(y + h - 12);
            ui.text(lay_.label_x - 8, hy, r.label, colors::kAccent);
            float lx = lay_.label_x - 8 + Ui::text_width(r.label) + 8;
            ui.fill(lx, hy + 4, (r.columns ? lay_.val_x - 8 : x1) - lx, 1, colors::kOutline);
            if (r.columns) {
                ui.text(lay_.val_x, hy, "Controller", colors::kDim);
                ui.text(key_column_x() + 8, hy, "Keyboard", colors::kDim);
            }
            return;
        }
        if (r.kind == Row::Kind::Preview) {
            ui.text(lay_.label_x, y + 8, r.label, colors::kDim);
            const float px = lay_.val_x - (touch ? 40 : 60);
            float ly = y + 22;
            for (const std::string& line :
                 Ui::wrap("Driving layout with these settings and your custom layout.", px - lay_.label_x - 12))
                ui.text(lay_.label_x, ly, line, colors::kDim), ly += 11;
            const bool inside = y >= lay_.list.y - 0.5f && y + h <= lay_.list.bottom() + 0.5f;
            app.touch().draw_preview(ui, {px, y + 4, x1 - px, h - 8}, inside);
            return;
        }
        if (selected || pressed) {
            ui.fill_round(x0, y + 1, x1 - x0, h - 2, touch ? 6.0f : 3.0f, pressed ? Color{62, 70, 100} : colors::kHighlight);
            ui.fill_round(x0, y + 4, 3, h - 8, 1.5f, colors::kAccent);
        } else if (touch && r.selectable()) {
            ui.fill(x0 + 8, y + h - 1, x1 - x0 - 16, 1, Color{34, 37, 48}); // row separators
        }
        const bool grey = !r.enabled || r.dim;
        Color label = r.kind == Row::Kind::Info ? colors::kDim : grey ? colors::kDim : selected ? colors::kAccent : colors::kText;
        const float meter_w = r.kind == Row::Kind::Binding ? 60 : 0; // its live meter, left of the value
        std::string lbl = Ui::elide(r.label, lay_.val_x - lay_.label_x - 12 - meter_w);
        ui.text(lay_.label_x, ty, lbl, label);
        if (r.restart && lay_.label_x + Ui::text_width(lbl) + 16 + Ui::text_width("RESTART") < lay_.val_x)
            ui.tag(lay_.label_x + Ui::text_width(lbl) + 8, ty, "RESTART", colors::kAccent);

        const float vx = lay_.val_x, vw = lay_.val_w;
        Color val = grey ? colors::kDim : colors::kText;
        switch (r.kind) {
        case Row::Kind::Toggle: ui.toggle_pill(vx, cy, r.on, !grey); break;
        case Row::Kind::Choice: {
            Color arrow = !grey ? (selected ? colors::kAccent : colors::kText) : colors::kOutline;
            if (touch) { // tap targets for the two halves
                const float bw = 26, bh = h - 8;
                ui.fill_round(vx, y + 4, bw, bh, 5, Color{40, 43, 54});
                ui.fill_round(vx + vw - bw, y + 4, bw, bh, 5, Color{40, 43, 54});
                ui.text_center_in(vx, bw, ty, "<", arrow);
                ui.text_center_in(vx + vw - bw, bw, ty, ">", arrow);
            } else {
                ui.text(vx, ty, "<", arrow);
                ui.text_right(vx + vw, ty, ">", arrow);
            }
            ui.text_center_in(vx, vw, ty, Ui::elide(r.value, vw - (touch ? 60 : 32)), val);
            break;
        }
        case Row::Kind::Slider:
            ui.slider(vx, cy, lay_.slider_w, r.frac, selected, !grey);
            ui.text_right(vx + vw, ty, r.value, val);
            break;
        case Row::Kind::Action:
            if (r.field) { // a text box with its text, and what a tap does
                const float bh = h - (touch ? 8 : 4), by = std::floor(cy - bh / 2), rad = touch ? 5.0f : 3.0f;
                ui.fill_round(vx, by, vw, bh, rad, colors::kBackground);
                ui.frame_round(vx, by, vw, bh, rad, 1, selected ? colors::kAccent : colors::kOutline);
                const char* edit = touch ? "Tap to rename" : "Rename";
                const float ew = Ui::text_width(edit);
                ui.text(vx + 8, ty, Ui::elide(r.value, vw - ew - 28), colors::kText);
                ui.text_right(vx + vw - 8, ty, edit, selected ? colors::kAccent : colors::kDim);
                break;
            }
            ui.text(vx, ty, Ui::elide(r.value, vw - 16), r.enabled || r.dim ? colors::kDim : colors::kBad);
            if (r.enabled && !r.dim) ui.text_right(vx + vw, ty, ">", selected ? colors::kAccent : colors::kOutline);
            break;
        case Row::Kind::Info:
            if (r.comparison.empty()) ui.text(vx, ty, Ui::elide(r.value, vw), colors::kText);
            else {
                ui.text(vx, ty, Ui::elide(r.value, vw / 2 - 4), colors::kText);
                ui.text(vx + vw / 2, ty, Ui::elide(r.comparison, vw / 2), colors::kText);
            }
            break;
        case Row::Kind::Binding: {
            const InputManager& in = app.input();
            const PadState& pad = r.race ? in.race_pad(r.player) : in.pad(r.player);
            const float mx = vx - meter_w, mw = 44, my = std::floor(cy - 3);
            if (r.action >= 0) {
                const bool held = in.action_held(r.player, PadAction(r.action));
                ui.bar(mx, my, mw, 6, held ? 1.0f : 0.0f, held ? colors::kGood : colors::kDim);
            } else if (r.target.kind == PadTarget::Kind::Button) {
                ui.bar(mx, my, mw, 6, pad.press(r.target.button) / 255.0f, pad.down(r.target.button) ? colors::kGood : colors::kDim);
            } else if (r.target.kind == PadTarget::Kind::Gear) {
                const bool held = pad.gear_down(r.target.gear);
                ui.bar(mx, my, mw, 6, held ? 1.0f : 0.0f, held ? colors::kGood : colors::kDim);
            } else if (r.target.kind == PadTarget::Kind::Clutch) {
                ui.bar(mx, my, mw, 6, pad.clutch / 255.0f, pad.clutch > 0 ? colors::kGood : colors::kDim);
            } else {
                const float v = std::clamp(pad.axis_f(r.target.axis), -1.0f, 1.0f), c = mx + mw / 2, w = mw / 2 * v;
                ui.fill(mx, my, mw, 6, colors::kPanel);
                ui.fill(w >= 0 ? c : c + w, my, std::fabs(w), 6, colors::kAccent);
                ui.frame(mx, my, mw, 6, colors::kHighlight);
            }
            const float kx = key_column_x();
            auto column = [&](float x, float w, const std::string& text, bool active) {
                const Color c = text.empty() ? colors::kOutline : !r.enabled ? colors::kDim
                                : selected && active ? colors::kAccent : colors::kText;
                ui.text(x, ty, Ui::elide(text.empty() ? "-" : text, w), c);
            };
            column(vx, kx - vx - 8, r.value, column_ == 0);
            ui.text(kx, ty, "|", colors::kOutline);
            column(kx + 8, vx + vw - kx - 8, r.keys, column_ == 1);
            break;
        }
        default: break;
        }
    }

    std::deque<Row> rows_; // Page builders keep references to earlier rows while adding more.
    int tab_ = 0;
    bool to_game_ = false;
    int focus_ = 0;        // make_settings_screen's focus, until the first build shows it
    int expert_row_ = -1;  // General: the Expert mode switch's row
    int sel_ = -1;
    float scroll_ = 0;
    bool follow_sel_ = true; // keep the selection in view (keyboard / pad); off while scrolling by touch
    int dragging_ = -1;      // slider row being dragged
    bool focus_tabs_ = false;
    bool preview_ = false;
    bool se_tried_ = false;
    SDL_AudioDeviceID heard_device_ = 0; // the output device as of the last frame
    Gesture gesture_;
    Press press_;
    Layout lay_;
    Capture capture_;    // a binding being captured (Controls)
    bool folder_picking_ = false; // a folder picker is open
    platform::FolderUse folder_use_ = platform::FolderUse::Music; // the open picker's
    struct SavesView {
        std::string folder, shown; // App::save_folder() as of the last look, and its name
        bool reachable = true;
    } saves_view_;
    bool access_refused_ = false; // Android: music access refused at the last pick
    struct Confirm {
        bool active = false, replace = false; // replace: the focused answer (Cancel first)
        std::string text, yes_label;
        std::function<void()> yes;
        UiRect cancel_rect, replace_rect;
    } confirm_;
    int column_ = 0;     // binding rows: 0 the controller's column, 1 the keyboard's
    int camera_page_ = 0;   // Cameras: the camera whose page is shown (its id; 0 the list)
    bool bench_page_ = false, bench_running_ = false; // Display: the benchmark's results page; a run seen going
    bool select_bench_ = false; // Display: select the benchmark's row when the page is built next (back from its results)
    int bench_row_ = -1;        // Display: the benchmark's row (-1: none)
    int bench_columns_ = -1, bench_end_ = 0; // the comparison's column labels and first row after the table
    std::string page_title_;    // a sub-page's name, after the title (sub_page)
    int select_camera_ = 0; // Cameras: the list's row to highlight when it is built next (a camera's id)
    bool select_first_ = false; // a camera's page: its first row highlighted when it is built next
    int new_camera_ = 0;        // Cameras: the camera being made in the editor (its page once saved)
    std::string script_editor_; // GT3R_CAMERA_EDITOR, until it is opened
    struct CameraFile {         // a camera file's dialog open (Export / Import)
        bool waiting = false, import = false;
        std::vector<race::CustomCamera> cams; // Export: what goes in the file
    } camera_file_;
    struct Naming {             // typing a camera's name
        bool active = false;
        int id = 0;
        std::string text;
        double blink = 0;                  // the caret's clock (s)
        UiRect field, clear, ok, cancel; // drawn last frame
        TextKeyboard keyboard; // in a headset, on a phone or tablet
        PointerInput pointer;
    } naming_;
    int rumble_player_ = 0;
    double rumble_left_ = 0; // Test rumble
    std::string note_;       // shown in the description area for note_left_ seconds
    double note_left_ = 0;
    menu::flow::MenuSounds sounds_;
};


} // namespace

std::unique_ptr<Screen> make_settings_screen(int tab, bool to_game, int focus) {
    return std::make_unique<SettingsScreen>(tab, to_game, focus);
}

GT3R_REGISTER_PLAYER_SCREEN_NO_DISC(settings, "settings", "Settings",
                             "Display, audio, controls, force feedback, touch and disc settings.", 3,
                             [] { return make_settings_screen(); });

} // namespace gt3r
