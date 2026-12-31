// Interactive GT3 menus (gt3r --screen gt3menu): the title menu, arcade mode,
// GT mode and options driven by the original .mbl flow and .pmb layouts
// through src/menu/flow (page manager, button lists, focus/feedback
// animations, menu sounds, loading transitions).
//
// Input (virtual pad, as in the US release): D-pad / left stick move,
// Circle or Cross confirm, Triangle or Square go back. Cancel on the title
// menu leaves the screen, as does the "GT3R menu" button drawn beside the
// title menu (Select, or a click / tap): our main menu is underneath. A mouse's
// right click is Cancel. With the debug overlay on, Select cycles the menu
// language (disc folders).
//
// Starting a race raises a menu::flow::GameRequest: a handler registered with
// set_game_request_handler() runs it; otherwise the "race" screen (time trial)
// is opened if it exists.
//
// Scripted screenshots:
//   GT3R_GT3MENU_SCRIPT="down,cross,wait:40,down"  keys run at start-up, one
//       60 Hz frame each (plus a release frame); wait:N idles N frames; p2:<key>
//       is player 2's key (the 2 player car page)
//   GT3R_GT3MENU_FREEZE=1   stop the menu clock after the script (so --shot
//       captures exactly the scripted frame, e.g. mid-transition)
//   GT3R_LANG=FR            menu language folder
//   GT3R_GT3MENU_OPEN=gt_mode:cd/cd_usa_ford   open a page directly

#include "game/gt_mode_menu.h"
#include "game/gt3_achievements.h"
#include "game/gt_save.h"
#include "app/screen_gt3menu.h"
#include "app/suspend_resume.h"
#include "app/landscape.h"
#include "game/replay_theater.h"
#include "app/app.h"
#include "app/presence.h"
#include "app/save_dialogs.h"
#include "base/config.h"
#include "app/screen_movies.h"
#include "app/screen_registry.h"
#include "base/log.h"
#include "race/suspend_gt_mode.h"
#include "race/suspend_saves.h"
#include "race/course_ahead.h"
#include "menu/flow/game_flow.h"
#include "menu/flow/gt_mode_hooks.h"
#include "menu/flow/menu_sound.h"
#include "menu/menu_renderer.h"
#include "menu/menu_scene.h"
#include "menu/menu_text.h"
#include "text/game_font.h"
#include "video/ipu.h"
#include "video/movie_player.h"

#include <algorithm>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace gt3r {

namespace {

using namespace gt3r::menu;
using namespace gt3r::menu::flow;

constexpr double kFrame = 1.0 / 60.0;

MenuKeys key_from_name(const std::string& s) {
    if (s == "up") return key_bit(MenuKey::Up);
    if (s == "down") return key_bit(MenuKey::Down);
    if (s == "left") return key_bit(MenuKey::Left);
    if (s == "right") return key_bit(MenuKey::Right);
    if (s == "cross" || s == "circle" || s == "x" || s == "ok") return key_bit(MenuKey::Confirm);
    if (s == "triangle" || s == "square" || s == "back") return key_bit(MenuKey::Cancel);
    if (s == "start") return key_bit(MenuKey::Start);
    if (s == "select") return key_bit(MenuKey::Select);
    if (s == "l1") return key_bit(MenuKey::L1);
    if (s == "r1") return key_bit(MenuKey::R1);
    if (s == "l2") return key_bit(MenuKey::L2);
    if (s == "r2") return key_bit(MenuKey::R2);
    return 0;
}

class Gt3MenuScreen : public Screen {
public:
    // `language_page`: PAL's first start, the language page (menu/language.mbl); the choice
    // goes to the config and the game starts (opening movie, title menu).
    explicit Gt3MenuScreen(bool language_page = false, std::optional<GameRequest> arm = std::nullopt)
        : language_page_(language_page), arm_(std::move(arm)) {}

    ~Gt3MenuScreen() override {
        movie_.stop();
        renderer_.reset();
        if (frame_) SDL_DestroyTexture(frame_);
        for (auto& [name, t] : stills_)
            if (t) SDL_DestroyTexture(t);
    }

    TouchLayout touch_layout() const override { return prompt_.is_open() ? TouchLayout::None : TouchLayout::Menu; }

    void on_event(App&, const SDL_Event& e) override {
        if (prompt_.is_open()) return prompt_.event(e);
        // Use real finger events once. A synthesized mouse release after
        // interruption must not trigger the title shortcut or the game.
        pointer_.event(e, true);
        using K = MenuAction::Kind;
        for (const auto& a : pointer_.take()) {
            const SDL_FPoint at{a.x, a.y};
            switch (a.kind) {
            case K::Press: press_ = at; break;
            case K::Hover: hover_ = at; break;
            case K::Back: back_click_ = true; break;
            case K::Wheel: wheels_.push_back({at, -a.wheel * 72.0f}); break;
            case K::Click:
                taps_.push_back({a.sx, a.sy});
                press_.reset();
                break;
            case K::Drag:
                drags_.push_back({press_.value_or(SDL_FPoint{a.sx, a.sy}), at});
                press_ = at;
                break;
            case K::DragEnd: press_.reset(); break;
            }
        }
    }

    bool follows_aspect() const override { return true; }

    void update(App& app, double dt) override {
        if (!flow_ && !init_tried_) {
            init_tried_ = true, init(app); // once: a failure shows its error (no retry every frame)
            if (flow_ && in_game_) return;  // (a script that started a race at once: back here when it ends)
        }
        if (!flow_) {
            if (app.menu().pressed(PadButton::Triangle)) app.pop();
            return;
        }
        if (language_page_) {
            if (std::optional<std::string> code = flow_->take_language()) {
                app.set_language(*code);
                app.pop();
                app.push_game_start();
                return;
            }
        } else if (app.language() != lang_ && !in_game_) {
            rebuild_flow(app); // chosen in the settings meanwhile
        }
        if (in_game_) {
            // Back from gameplay (the pushed screen was popped).
            in_game_ = false;
            if (attract_movie_ && !movie_skipped_) {
                menu::flow::GameResult done;
                done.mode = "movie";
                done.finished = true;
                menu::flow::post_game_result(std::move(done));
            }
            attract_movie_ = false;
            flow_->game_finished();
            // The attract sequence goes on (the next demo, the opening movie): no menu page comes between, the race
            // exit's transition left the screen black and the next step loads under it (issue 634).
            cover_transition_ = flow_->attract();
            achievement_menu(app, true);
            if (!script_.empty()) run_script(app);
        }
        if (frozen_) {
            taps_.clear();
            drags_.clear();
            wheels_.clear();
            hover_.reset();
            back_click_ = false;
            return;
        }
        if (prompt_.is_open()) {
            answer_prompt(app, prompt_.update(app));
            return;
        }
        if (hover_) {
            if (float mx, my; ui_to_menu(app.ui(), *hover_, mx, my)) flow_->hover(mx, my);
            hover_.reset();
        }
        // Drags and the wheel scroll the music list (menu units, y up: a drag up moves it up).
        for (const auto& [from, to] : drags_)
            if (float x0, y0, x1, y1; ui_to_menu(app.ui(), from, x0, y0) && ui_to_menu(app.ui(), to, x1, y1))
                flow_->scroll(x0, y0, y1 - y0);
        drags_.clear();
        for (const auto& [at, dy] : wheels_)
            if (float mx, my; ui_to_menu(app.ui(), at, mx, my)) flow_->scroll(mx, my, dy);
        wheels_.clear();
        const bool title = on_title();
        for (SDL_FPoint p : taps_) {
            if (title && gt3r_button_.contains(p.x, p.y)) {
                taps_.clear();
                app.pop();
                return;
            }
            if (title && resume_button_.contains(p.x, p.y)) { // our main menu's Resume race page
                taps_.clear();
                app.pop();
                app.push(make_suspended_screen());
                return;
            }
            if (float mx, my; ui_to_menu(app.ui(), p, mx, my)) flow_->tap(mx, my);
        }
        taps_.clear();
        if (std::exchange(back_click_, false)) {
            if (title) { // as Cancel on the title menu: our main menu
                app.pop();
                return;
            }
            flow_->back();
        }
        MenuKeys keys = keys_from_pad(app.input().menu_pad()); // player 1's (or any device's: menu_pad)
        held_over_ &= keys; // keys held since another screen was on top: ignored until released
        keys &= MenuKeys(~held_over_);
        flow_->set_player2_keys(keys_from_pad(app.input().pad(1))); // 2 Player car page
        // Select: next language the disc runs in (App::languages; a PAL disc's five), a
        // development aid, only with the debug overlay on: a stray Select / Tab must not switch a
        // player's game to another language.
        const char* dbg_env = std::getenv("GT3R_GT3MENU_DEBUG");
        const bool debug = (dbg_env && *dbg_env && *dbg_env != '0') ||
                           to_lower(app.config().get("gt3menu", "debug").value_or("off")) == "on";
        const bool select = (keys & key_bit(MenuKey::Select)) && !(prev_keys_ & key_bit(MenuKey::Select));
        if (debug && select) cycle_language(app);
        // Cancel or Select (the GT3R menu button) on the title menu leaves the screen for our
        // main menu (the original has no way back there).
        if (title && (((keys & key_bit(MenuKey::Cancel)) && !(prev_keys_ & key_bit(MenuKey::Cancel))) || (select && !debug))) {
            app.pop();
            return;
        }
        prev_keys_ = keys;
        acc_ += dt;
        while (acc_ >= kFrame) {
            acc_ -= kFrame;
            step(app, keys, acc_ < kFrame);
            if (flow_->switch_due()) break; // show the black frame before the next tick loads
        }
    }

    void render(App& app, Ui& ui) override {
        if (!flow_) {
            ui.header("GAME MENUS", "");
            ui.text(8, 40, error_.empty() ? "loading..." : error_, colors::kBad);
            ui.footer("{Triangle}: back");
            return;
        }
        // A demo can pop before the menu's first update. Keep its black frame across the
        // whole window instead of presenting the previous menu canvas for that one frame.
        if (in_game_ && flow_->attract()) {
            ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 255});
            return;
        }
        draw_frame(app);
        // 4:3 picture in the middle of the game area.
        const UiRect pic = ui.picture43();
        const SDL_FRect dst{pic.x, pic.y, pic.w, pic.h};
        // Between attract steps the whole window is black, as the race's loading screen is: the bars beside the 4:3
        // picture would frame a black box (issue 634). The picture still draws (the "still loading" square).
        if (attract_gap_ && transition_.active()) ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 255});
        if (frame_) SDL_RenderTexture(app.renderer(), canvas_.shown(frame_), nullptr, &dst);
        const char* dbg_env = std::getenv("GT3R_GT3MENU_DEBUG");
        const bool debug = (dbg_env && *dbg_env && *dbg_env != '0') ||
                           to_lower(app.config().get("gt3menu", "debug").value_or("off")) == "on";
        // Our main menu (settings, mods, online, ...), in the bar beside the title menu.
        gt3r_button_ = resume_button_ = {};
        if (on_title()) {
            refresh_resume_hint(app);
            const UiRect b = gt3r_button_ = gt3r_menu_button(app);
            auto draw = [&](float dx, float dy) {
                const UiRect d{b.x + dx, b.y + dy, b.w, b.h};
                menu_button(ui, d, "GT3R menu", press_ && b.contains(press_->x, press_->y));
                // The debug overlay uses Select for language changes. Cancel still opens the menu.
                if (!ui.touch() && b.bottom() + 16 <= ui.height())
                    ui.label({d.x, d.bottom() + 2, d.w, 16}, debug ? "{Triangle}" : "{Select}", 14, colors::kText, 0.5f);
            };
            // Left of the game area (4:3 on a wider window): drawn across the whole window.
            const auto draw_beside = [&](const std::function<void(float, float)>& fn) {
                if (b.x < 0) app.touch().draw_whole_window(ui, fn);
                else fn(0, 0);
            };
            ui.touch_first(b);
            draw_beside(draw);
            // Resume is a separate pointer shortcut. Select opens the main menu.
            if (resume_hint_ && ui.touch()) {
                const UiRect r = resume_button_ = {b.x, std::max(4.0f, b.y - b.h - 4), b.w, b.h};
                ui.touch_first(r);
                draw_beside([&](float dx, float dy) {
                    menu_button(ui, {r.x + dx, r.y + dy, r.w, r.h}, "Resume race", press_ && r.contains(press_->x, press_->y));
                });
            } else if (resume_hint_) {
                const UiRect r = resume_button_ = {b.x < 0 ? 8 : b.x, std::max(8.0f, b.y - 16.0f), b.w, 12};
                ui.text(r.x, r.y, "Resume race", colors::kDim);
            }
        }
        // Developer overlay (language, page name, flow log lines): `[gt3menu] debug = on`
        // (or GT3R_GT3MENU_DEBUG=1).
        if (debug) {
            ui.text(4, 4, lang_, colors::kDim);
            if (const MenuController* c = flow_->controller(); c && c->has_page()) {
                std::string pg = c->page_name();
                for (size_t i = 0; i < pg.size(); i += 9) ui.text(4, 18 + float(i / 9) * 10, pg.substr(i, 9), colors::kDim);
            }
        }
        float y = ui.height() - 12;
        if (debug)
            for (auto it = messages_.rbegin(); it != messages_.rend() && y > ui.height() - 60; ++it, y -= 10)
                ui.text(dst.x + 4, y, it->text, colors::kAccent);
        prompt_.render(ui);
    }

    bool update_prompts() const override { return on_title() && !prompt_.is_open(); } // the update dialog, on the title page only

private:
    // The "GT3R menu" button, in the left bar beside the 4:3 picture (UI units): the game
    // area's, or with a 4:3 game area the window's bar left of it (negative x); over the
    // picture's bottom left corner when the window has no bar. Above the on-screen D-pad while
    // the touch controls are up, so a finger reaches it.
    static UiRect gt3r_menu_button(App& app) {
        const Ui& ui = app.ui();
        const UiRect pic = ui.picture43();
        const SDL_FRect safe = app.safe_area_window();
        float x0 = 0, y0 = 0;
        if (!SDL_RenderCoordinatesFromWindow(app.renderer(), safe.x, safe.y, &x0, &y0)) x0 = y0 = 0;
        const float bh = ui.touch() ? 44.0f : 32.0f;
        const float by = ui.height() - bh - (ui.touch() ? 15 : 20);
        const float width = std::min(99.0f, pic.x - x0 - 8);
        const TouchRect r = app.touch().clear_above({width >= 74 ? x0 + 4 : std::max(x0, pic.x) + 6,
                                                     by, width >= 74 ? width : 94, bh});
        return {r.x, std::max(std::max(4.0f, y0), r.y), r.w, r.h};
    }

    bool on_title() const {
        return !language_page_ && flow_ && flow_->on_title_page(); // (Concept: its title page ar/push_start)
    }

    // The title's GT3R menu button (the game's own items take A as Cross after a hover).
    bool clickable(float x, float y) const override {
        return prompt_.is_open() ? prompt_.clickable(x, y) : on_title() && (gt3r_button_.contains(x, y) || resume_button_.contains(x, y));
    }

    // Ours: a suspended race of the saved game cannot be resumed once the game has moved on (race/suspend_gt_mode.h), so the
    // menus ask before that: as GT Mode is opened, and as an arcade race starts in the garage car of the suspended race. Asked
    // once for a race while the menus are open. The arcade otherwise leaves it alone, and nothing is asked.
    bool ask_about_suspended(App& app, const GameRequest* race) {
        if (!app.vfs() || (race && race->mode.rfind("go_", 0) == 0)) return false; // (GT Mode's: asked on its way in)
        for (race::suspend::SuspendedRun& run : suspend_ux::suspend_saves(app).runs()) {
            const race::suspend::xs::LaunchMetadata& launch = *run.probe.launch;
            if (!launch.base_save_existed || asked_.count(run.probe.resume->run_id)) continue;
            if (race && !race::suspend::moves_career_on(launch, *race)) continue;
            if (!suspend_ux::resumable(app, run)) continue;
            held_start_.reset();
            if (race) held_start_ = *race;
            pointer_.clear();
            press_.reset();
            prompt_.open(std::move(run), race ? "Start new race" : "Open GT Mode",
                         race ? "The new race uses the same car. Once it ends, the suspended race can no longer be resumed."
                              : "If you race, shop or change a car in GT Mode, the suspended race can no longer be resumed.");
            return true;
        }
        return false;
    }

    void answer_prompt(App& app, SuspendPrompt::Choice c) {
        if (c == SuspendPrompt::Choice::None) return;
        held_over_ = MenuKeys(~0); // (the keys still held then)
        acc_ = 0;
        if (c == SuspendPrompt::Choice::Resume) {
            const std::string why = suspend_ux::resume_run(app, prompt_.run(), [this](const GameRequest& r) {
                GameRequest armed = r;
                game::restore_suspended_race_request(armed);
                flow_->arm_suspended_game(armed);
                in_game_ = true;
            });
            if (!why.empty()) return prompt_.set_message(why);
            prompt_.close(), held_start_.reset(), transition_.stop();
            return;
        }
        const u64 run_id = prompt_.run().probe.resume->run_id;
        prompt_.close();
        const std::optional<GameRequest> start = std::exchange(held_start_, std::nullopt);
        if (c == SuspendPrompt::Choice::GoOn) {
            asked_.insert(run_id);
            if (start) start_game(app, *start);
            else flow_->enter_gt_mode();
        } else if (start) {
            flow_->game_finished(); // the arcade's menus again, nothing started
        }
    }
    SuspendPrompt prompt_;
    std::optional<GameRequest> held_start_; // the arcade race the prompt holds
    std::set<u64> asked_;                   // the runs the player went on without

    // The Discord status (app/presence.h): which part of the game's menus is open.
    bool presence(App&, PresenceText& t) override {
        if (language_page_ || !flow_ || !flow_->controller()) return false;
        if (flow_->attract()) {
            t.details = "Watching the demo";
            return true;
        }
        const std::string& c = flow_->control();
        if (flow_->on_title_page() || (c == "gt_mode" && flow_->controller()->page_name() == "root")) t.details = "Title menu";
        else if (c == "gt_mode") {
            t.details = "GT Mode";
            if (game::GtModeSession* s = game::gt_mode_session()) t.state = "Day " + std::to_string(s->gt().state().day);
        } else if (c == "arcade") t.details = "Arcade";
        else if (c == "option") t.details = "Options";
        else if (c == "memorycard") t.details = flow_->theater() ? "Replay Theater" : "Saving and loading";
        else if (c == "logger") t.details = "Analyzer";
        else t.details = "In the menus";
        return true;
    }

    // The title's note that a race is suspended. Looked for on the first title draw and then every 60th, and the
    // files are only read when they changed.
    void refresh_resume_hint(App& app) {
        if (--hint_cooldown_ > 0) return;
        hint_cooldown_ = 60;
        const race::suspend::SuspendSaves saves(game::user_data_dir(), app.vfs()->disc_key());
        std::string stamp = saves.stamp();
        if (stamp == hint_stamp_) return;
        hint_stamp_ = std::move(stamp);
        resume_hint_ = !saves.runs().empty();
    }
    bool resume_hint_ = false;
    std::string hint_stamp_;
    int hint_cooldown_ = 0;

    std::string menu_music_; // the menu's current BGM sequence ("" = none)
    struct Message {
        std::string text;
        int frames;
    };

    void init(App& app) {
        if (!language_page_) app.achievements.reset_progress();
        lang_ = app.language();
        languages_ = app.languages();
        // The language page shows before a language is chosen: in the region's own (British English).
        if (language_page_) lang_ = text::language_code(app.vfs()->region().default_language());
        renderer_ = std::make_unique<MenuRenderer>(app.renderer());
        // "mpeg" widgets show the background movie.
        // GT mode: 3D car renders on top of the widget's own art.
        renderer_->set_widget_overlay_drawer([this, &app](SDL_Renderer* r, const Element& e, const SDL_FRect& box,
                                                          float alpha) {
            // (Concept's control too: the Game Status show room's car.)
            if (flow_ && (flow_->gt_active() || flow_->control() == "concept"))
                if (const GtModeWidgetDrawer& d = gt_mode_widget_drawer(); d && flow_->controller())
                    d(app, r, e, box, alpha, flow_->controller()->page_name(), element_image(renderer_->drawing_scene(), e),
                      &canvas_);
            // 2 Player car page: each player's car ("ar/select_car_2p:<entry>#paint@age%player");
            // player 2's draw comes one page width to the right.
            if (flow_ && flow_->arcade_pages() && flow_->two_player(0) && e.name == "car") {
                if (const GtModeWidgetDrawer& d = gt_mode_widget_drawer(); d) {
                    const float page_w = box.w;
                    const int p = box.x >= page_w * 0.5f ? 1 : 0;
                    const GameFlow::TwoPlayer& t = *flow_->two_player(p);
                    if (t.state >= 4 && !t.cars.empty()) {
                        SDL_FRect b = box;
                        if (p == 1) b.x -= page_w;
                        d(app, r, e, b, alpha,
                          "ar/select_car_2p:" + t.cars[size_t(t.car)] + "#" + std::to_string(t.paint) + "@" +
                              std::to_string(t.age) + "%" + std::to_string(p),
                          element_image(renderer_->drawing_scene(), e), &canvas_);
                    }
                }
                return;
            }
            // Arcade car pickers: the focused car in 3D ("<page>:<entry>").
            if (flow_ && flow_->arcade_pages() && flow_->carousel() && e.name == "car")
                if (const GtModeWidgetDrawer& d = gt_mode_widget_drawer(); d && flow_->controller()) {
                    const GameFlow::Carousel& c = *flow_->carousel();
                    d(app, r, e, box, alpha,
                      c.page + ":" + c.entries[size_t(c.index)] + "#" + std::to_string(flow_->car_paint()) + "@" +
                          std::to_string(c.age),
                      element_image(renderer_->drawing_scene(), e), &canvas_);
                }
        });
        renderer_->set_widget_drawer([this, &app](SDL_Renderer* r, const Element& e, const SDL_FRect& box, float alpha) {
            if (!e.widget_class || e.widget_class->rfind("mpeg", 0) != 0) return;
            // Arcade course / class pickers: the entry's still (stream/course.ipic) until its
            // movie's first picture is up (the texture holds the entry before's last picture until then).
            if (*e.widget_class != "mpeg" && flow_ && flow_->carousel()) {
                const GameFlow::Carousel& c = *flow_->carousel();
                const std::string& id = c.entries[size_t(c.index)];
                if (movie_.picture_name() != "stream/" + id + "_full.pss" || !movie_.texture()) {
                    if (SDL_Texture* t = still(app, r, id)) {
                        float tw = 0, th = 0;
                        SDL_GetTextureSize(t, &tw, &th);
                        draw_modulated(r, t, SDL_FRect{0, 0, tw, th}, box, e, alpha);
                    }
                    return;
                }
            }
            if (!movie_.texture()) return;
            SDL_FRect src, dst;
            movie_.picture_rects(box, src, dst); // handles field-split movies
            draw_modulated(r, movie_.texture(), src, dst, e, alpha);
        });
        // Car page steps: Blur2D over the page drawn so far, the 3D car included.
        renderer_->set_blur_drawer([this](SDL_Renderer* r, float radius) { canvas_.blur(r, radius); });
        if (fonts_.load(*app.vfs(), app.renderer())) renderer_->set_text_drawer(make_game_font_drawer(fonts_));
        sounds_.load(*app.vfs());
        apply_options(app);
        try {
            flow_ = std::make_unique<GameFlow>(vfs_reader(*app.vfs()), lang_);
            flow_->measure_text = make_game_font_measure(fonts_);
            connect_options(app);
            game::install_replay_theater(app.save_folder(), app.vfs()); // Replay Theater files
            install_save_dialogs(app);                                // the save page's file dialogs
            if (language_page_) flow_->start("language", app.vfs()->region().language_page());
            else flow_->start();
            if (arm_) {
                game::restore_suspended_race_request(*arm_);
                flow_->arm_suspended_game(*arm_);
                in_game_ = true;
            }
        } catch (const std::exception& e) {
            error_ = e.what();
            LOG_WARN("gt3menu: %s", e.what());
            flow_.reset();
            return;
        }
        // GT3R_GT3MENU_OPEN="<set>:<page>" (e.g. gt_mode:cd/cd_usa_ford) opens a page directly.
        if (const char* env = std::getenv("GT3R_GT3MENU_OPEN")) {
            std::string s = env;
            if (size_t c = s.find(':'); c != std::string::npos) flow_->debug_open(s.substr(0, c), s.substr(c + 1));
        }
        // Scripted input for screenshots.
        if (const char* env = std::getenv("GT3R_GT3MENU_SCRIPT")) {
            std::string s = env;
            size_t start = 0;
            for (;;) {
                size_t c = s.find(',', start);
                std::string tok = s.substr(start, c == std::string::npos ? c : c - start);
                if (tok.rfind("wait:", 0) == 0) {
                    for (int i = std::atoi(tok.c_str() + 5); i > 0; --i) script_.push_back({0, 0});
                } else if (MenuKeys k2 = tok.rfind("p2:", 0) == 0 ? key_from_name(tok.substr(3)) : 0) {
                    script_.push_back({0, k2});
                    script_.push_back({0, 0});
                } else if (MenuKeys k = key_from_name(tok)) {
                    script_.push_back({k, 0});
                    script_.push_back({0, 0});
                } else if (!tok.empty()) {
                    LOG_WARN("gt3menu: unknown script token '%s'", tok.c_str());
                }
                if (c == std::string::npos) break;
                start = c + 1;
            }
            // Let the first page settle before the scripted keys.
            for (int i = 0; i < 30; ++i) script_.push_front({0, 0});
            run_script(app);
            const char* fr = std::getenv("GT3R_GT3MENU_FREEZE");
            frozen_ = fr && *fr && *fr != '0';
        }
    }

    // Scripted keys, one per frame; a game request pauses the script until gameplay returns
    // (with GT3R_GTMODE_FAKE_RACE the rest then drives the result pages, e.g. the name entry).
    void run_script(App& app) {
        while (!script_.empty() && !flow_->waiting_for_game()) {
            const auto [k, k2] = script_.front();
            script_.pop_front();
            flow_->set_player2_keys(k2);
            step(app, k);
        }
    }

    void cycle_language(App& app) {
        if (languages_.size() < 2) return;
        auto it = std::find(languages_.begin(), languages_.end(), lang_);
        size_t i = it == languages_.end() ? 0 : size_t(it - languages_.begin());
        app.set_language(languages_[(i + 1) % languages_.size()]);
        rebuild_flow(app);
    }

    // The menus again in the game's current language, from the title.
    void rebuild_flow(App& app) {
        lang_ = app.language();
        renderer_->clear_cache();
        flow_ = std::make_unique<GameFlow>(vfs_reader(*app.vfs()), lang_);
        flow_->measure_text = make_game_font_measure(fonts_);
        connect_options(app);
        flow_->start();
        transition_.stop();
    }

    void achievement_menu(App& app, bool result) {
        auto* m = app.achievements.memory();
        if (!m || !app.disc() || language_page_ || flow_->attract()) return;
        auto* session = game::gt_mode_session();
        if (session && session->save_path() != achievement_save_) {
            if (!achievement_save_.empty()) app.achievements.reset_progress();
            achievement_save_ = session->save_path();
        }
        const auto* save = session ? &session->gt().state() : nullptr;
        // The result (including a championship prize) is applied before
        // returning to GT Mode. Between rounds the game goes straight on.
        bool champ = save && save->championship.active();
        bool gt_menu = !result && !champ && flow_->control() == "gt_mode" && !flow_->waiting_for_game();
        game::gt3_menu(*m, app.disc()->info().region, save, session ? std::string_view(session->race_code) : "",
                       champ, gt_menu);
        app.achievements.frame();
    }

    // One 60 Hz frame of the menu, including its picture (transitions accumulate on the previous
    // frame, so every frame counts). `draw` false: another tick follows at once, catching up on a
    // slow frame: only the last picture shows, and a page's 3D passes would slow the next frame.
    void step(App& app, MenuKeys keys, bool draw = true) {
        flow_->tick(keys);
        achievement_menu(app, false);
        // A race chosen: its course is read and built on a thread while the transition runs (race/course_ahead.h).
        if (const std::optional<GameRequest>& r = flow_->pending_request(); !r) {
            course_ahead_ = false;
        } else if (!course_ahead_ && r->kind == GameRequest::Kind::StartRace && r->mode != "online_battle" &&
                   !r->course.empty()) {
            course_ahead_ = true;
            if (app.vfs() && app.gpu())
                race::build_course_ahead(app.vfs()->weak_from_this().lock(), *app.gpu(),
                                         course_file_path(*app.vfs(), r->course), r->course,
                                         true /* RaceScreen's preset_.sheen default */);
        }
        for (const std::string& s : flow_->take_sounds()) sounds_.play(app.audio().voices(), s);
        for (std::string& m : flow_->take_log()) messages_.push_back({std::move(m), 240});
        if (messages_.size() > 4) messages_.erase(messages_.begin());
        for (Message& m : messages_) --m.frames;
        messages_.erase(std::remove_if(messages_.begin(), messages_.end(), [](const Message& m) { return m.frames <= 0; }),
                        messages_.end());
        if (auto t = flow_->take_transition()) {
            transition_.start(*t);
            if (cover_transition_) transition_.cover();
            attract_gap_ = cover_transition_;
            cover_transition_ = false;
        }
        if (auto mv = flow_->take_movie()) start_movie(app, *mv);
        if (auto m = flow_->take_music()) {
            menu_music_ = *m;
            if (m->empty() || !menu_bgm_on(app)) app.audio().stop_music();
            else if (!app.audio().play_sequence(*app.vfs(), *m, bgm::kMenuVolume)) // menu level (music §6)
                LOG_WARN("gt3menu: no sequence %s", m->c_str());
        }
        // The Options music list's preview: the focused race song's intro, looping, at level 1.0,
        // whatever the Menu BGM option (menus §10.1).
        // Ours: one of the player's songs from its start.
        if (auto p = flow_->take_preview()) {
            menu_music_.clear();
            if (!p->file.empty()) {
                const race::CustomSong* song = app.music_library().find_path(p->file);
                app.audio().bgm().play_file(app.audio(), p->file, bgm::kRace, true, 1.0f, true,
                                            song ? app.music_library().gain(*song) : 1.0f);
                if (song) app.music_library().want_measured(song->id); // for its next play
            }
            else if (p->track < 0) app.audio().bgm().stop(app.audio());
            else app.audio().bgm().play_if_different(app.audio(), *app.vfs(), bgm::kRace, p->track | bgm::kIntro, true, 1.0f);
        }
        if (auto r = flow_->take_request(); r && !(r->kind == GameRequest::Kind::StartRace && ask_about_suspended(app, &*r)))
            start_game(app, *r);
        const bool controllers = flow_->take_controller_settings(), expert = !controllers && flow_->take_expert_settings();
        if (controllers || expert) {
            // Our settings over the menus (Key Configuration's Controller Settings, GT Mode's Expert panel): the
            // menus wait on their page underneath and go on when it closes, without the keys still held then.
            app.push(expert ? make_settings_screen(0, true, kSettingsFocusExpert)
                            : make_settings_screen(kSettingsTabControls, true));
            held_over_ = MenuKeys(~0);
            acc_ = 0;
        }
        ++pending_draws_;
        if (draw) draw_frame(app);
    }

    // Options menu values ([options] in config.ini): Menu BGM / Menu SE apply at once.
    static bool menu_bgm_on(App& app) { return option_value(&app.config(), "menu_bgm") != "off"; }
    void apply_options(App& app) {
        bool se = option_value(&app.config(), "menu_se") != "off";
        if (auto v = app.config().get("audio", "menu_se")) se = se && to_lower(*v) != "off"; // older key
        sounds_.set_enabled(se);
    }
    void connect_options(App& app) {
        flow_->hold_gt_mode = [this, &app] { return ask_about_suspended(app, nullptr); };
        flow_->set_music_library(&app.music_library());
        flow_->set_options(&app.config(), [this, &app] {
            app.save_config();
            apply_options(app);
            if (!menu_bgm_on(app)) app.audio().stop_music();
            else if (!menu_music_.empty() && !app.audio().sequence_playing())
                app.audio().play_sequence(*app.vfs(), menu_music_, bgm::kMenuVolume);
        });
    }

    void start_movie(App& app, const std::string& path) {
        movie_path_ = path;
        movie_.stop();
        if (path.empty()) return;
        // A page's movie that this disc does not have: none, quietly (GT3's names on a Concept disc, a release
        // without a file its page table names).
        if (!app.vfs()->exists(path)) {
            movie_path_.clear();
            return;
        }
        try {
            movie_.set_audio_device(app.audio().output_device_id());
            movie_.start(video::open_movie(*app.vfs(), path), app.audio().music_volume(), 0.0, path);
        } catch (const std::exception& e) {
            LOG_WARN("gt3menu: movie %s: %s", path.c_str(), e.what());
            movie_path_.clear();
        }
    }

    void start_game(App& app, const GameRequest& r) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "start race: %s code=%s course=%s car=%s", r.mode.c_str(),
                      r.race_code.c_str(), r.course.c_str(), r.car.c_str());
        LOG_INFO("gt3menu: %s", buf);
        messages_.push_back({buf, 300});
        if (const menu::flow::GtModeWidgetRelease& release = menu::flow::gt_mode_widget_release()) release(app);
        // The race keeps this frame and its transition on screen while it loads (menus §6);
        // the slot is emptied again once the request has been handed on.
        menu::flow::LoadingPicture& loading = menu::flow::race_loading_picture();
        loading.frame = canvas_.shown(frame_);
        loading.transition = transition_;
        struct Clear {
            ~Clear() { menu::flow::race_loading_picture() = {}; }
        } clear;
        transition_.stop();
        if (r.kind == GameRequest::Kind::PlayMovie) {
            // GT-mode endings: the movie screen pops itself; the menu then resumes.
            // (An attract movie that played to its end counts as finished: the sequence goes on; a skipped one ends it.)
            MovieScreenOptions mo;
            movie_skipped_ = false;
            mo.skipped = &movie_skipped_;
            attract_movie_ = flow_->attract();
            play_movie(app, r.course, {}, mo);
            in_game_ = true;
            return;
        }
        if (const GameRequestHandler& h = game_request_handler(); h && h(r, app)) {
            in_game_ = true;
            return;
        }
        for (const ScreenEntry& e : screen_registry())
            if (std::string_view(e.id) == "race") {
                app.push(e.factory());
                in_game_ = true;
                return;
            }
        flow_->game_finished(); // nothing to run: straight back to the menu
    }

    void draw_frame(App& app) {
        if (pending_draws_ == 0) return;
        SDL_Renderer* r = app.renderer();
        if (!frame_) {
            frame_ = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, int(kMenuWidth),
                                       int(kMenuHeight));
            if (!frame_) return;
            SDL_SetTextureScaleMode(frame_, SDL_SCALEMODE_LINEAR);
        }
        if (!movie_path_.empty()) {
            if (movie_.finished()) start_movie(app, movie_path_); // loops
            movie_.update(r);
        }
        const SDL_Point size = app.menu_model_size(); // (of the window: before the target changes)
        SDL_Texture* prev = SDL_GetRenderTarget(r);
        if (flow_->switching() || flow_->waiting_for_game()) {
            // Loading transition: drawn over the last menu picture, once per frame.
            SDL_Texture* picture = canvas_.shown(frame_);
            float w = kMenuWidth, h = kMenuHeight;
            SDL_GetTextureSize(picture, &w, &h);
            SDL_SetRenderTarget(r, picture);
            if (flow_->switch_due()) transition_.cover(); // it ends in black before the cut
            for (; pending_draws_ > 0; --pending_draws_) transition_.draw_frame(r, SDL_FRect{0, 0, w, h});
        } else {
            transition_.stop();
            pending_draws_ = 0;
            SDL_SetRenderTarget(r, frame_);
            canvas_.begin(r, frame_, size.x, size.y);
            SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
            SDL_RenderClear(r);
            RenderOptions ro;
            ro.widget_labels = false;
            renderer_->draw_elements(flow_->draw_list(), ro, SDL_FRect{0, 0, kMenuWidth, kMenuHeight});
            canvas_.end(r);
        }
        SDL_SetRenderTarget(r, prev);
        if (const menu::flow::GtModeWidgetRelease& trim = menu::flow::gt_mode_widget_trim()) trim(app);
    }

    text::GameFonts fonts_; // before renderer_: the text drawer refers to it
    std::unique_ptr<MenuRenderer> renderer_;
    std::unique_ptr<GameFlow> flow_;
    MenuSounds sounds_;
    ScreenTransition transition_;
    video::MoviePlayer movie_;
    std::string movie_path_;
    // Course / class preview stills (stream/course.ipic), as textures.
    video::CoursePreviews previews_;
    bool previews_loaded_ = false;
    std::map<std::string, SDL_Texture*> stills_;

    // A movie / still in a movie widget, modulated by the widget's corner colours (GS
    // units: 0x80 = 1.0; e.g. the car page's movie fades out towards its bottom edge).
    static void draw_modulated(SDL_Renderer* r, SDL_Texture* t, const SDL_FRect& src, const SDL_FRect& dst,
                               const Element& e, float alpha) {
        float tw = 0, th = 0;
        SDL_GetTextureSize(t, &tw, &th);
        if (tw <= 0 || th <= 0) return;
        const SDL_FPoint pos[4] = {{dst.x, dst.y}, {dst.x + dst.w, dst.y}, {dst.x + dst.w, dst.y + dst.h},
                                   {dst.x, dst.y + dst.h}};
        const SDL_FPoint uv[4] = {{src.x / tw, src.y / th},
                                  {(src.x + src.w) / tw, src.y / th},
                                  {(src.x + src.w) / tw, (src.y + src.h) / th},
                                  {src.x / tw, (src.y + src.h) / th}};
        SDL_Vertex v[4];
        for (int i = 0; i < 4; ++i) {
            SDL_FColor c{1, 1, 1, 1};
            if (e.colors) {
                const auto& k = (*e.colors)[size_t(3 - i)]; // listed from the bottom-left (y up)
                c = {std::min(1.0f, k.r / 128.0f), std::min(1.0f, k.g / 128.0f), std::min(1.0f, k.b / 128.0f),
                     std::min(1.0f, k.a / 128.0f)};
            }
            c.a *= alpha;
            v[i] = {pos[i], c, uv[i]};
        }
        static const int idx[6] = {0, 1, 2, 0, 2, 3};
        // The movie's YUV texture has no alpha of its own and so no blending by default: the
        // corner alphas fade it into the page.
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        SDL_RenderGeometry(r, t, v, 4, idx, 6);
    }

    SDL_Texture* still(App& app, SDL_Renderer* r, const std::string& name) {
        if (!previews_loaded_) {
            previews_loaded_ = true;
            if (app.vfs()) previews_.load(*app.vfs());
        }
        auto it = stills_.find(name);
        if (it != stills_.end()) return it->second;
        SDL_Texture* t = nullptr;
        if (const video::RgbaImage* img = previews_.image(name)) {
            t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, img->width, img->height);
            if (t) SDL_UpdateTexture(t, nullptr, img->rgba.data(), img->width * 4);
        }
        stills_[name] = t;
        return t;
    }
    SDL_Texture* frame_ = nullptr;
    MenuCanvas canvas_;
    int pending_draws_ = 1;
    double acc_ = 0;
    MenuKeys prev_keys_ = 0;
    MenuKeys held_over_ = 0; // see update()
    std::optional<SDL_FPoint> press_; // left button / finger down, UI units
    std::vector<SDL_FPoint> taps_;    // taps since the last update()
    std::optional<SDL_FPoint> hover_; // the hovering pointer's last move since the last update()
    bool back_click_ = false;         // a right click since the last update(): Cancel
    // Ours: a press dragged past the tap distance, its moves since the last update(), the
    // wheel's (where, layout units).
    PointerInput pointer_;
    std::vector<std::pair<SDL_FPoint, SDL_FPoint>> drags_;
    std::vector<std::pair<SDL_FPoint, float>> wheels_;
    bool in_game_ = false;
    bool course_ahead_ = false; // the pending race's course asked for (build_course_ahead)
    bool cover_transition_ = false; // the next transition starts black (back from an attract demo that goes on)
    bool attract_gap_ = false;      // the running transition is that one: the whole window black
    bool movie_skipped_ = false, attract_movie_ = false; // the flow's movie on screen: ended by a button; an attract step
    bool frozen_ = false;
    std::deque<std::pair<MenuKeys, MenuKeys>> script_; // GT3R_GT3MENU_SCRIPT: player 1's and player 2's keys a frame
    std::vector<Message> messages_;
    std::string achievement_save_;
    std::string lang_ = "US";
    std::vector<std::string> languages_;
    bool language_page_ = false;
    std::optional<GameRequest> arm_;
    UiRect gt3r_button_, resume_button_; // as last drawn (none off the title)
    std::string error_;
    bool init_tried_ = false;
};

} // namespace

u16 keys_from_pad(const PadState& pad) {
    using menu::flow::MenuKey;
    u16 k = 0;
    auto set = [&](MenuKey key, bool on) {
        if (on) k |= menu::flow::key_bit(key);
    };
    // Left stick doubles the D-pad (threshold +-0x40 around the centre).
    set(MenuKey::Up, pad.down(PadButton::Up) || pad.axis(PadAxis::LY) < 0x40);
    set(MenuKey::Down, pad.down(PadButton::Down) || pad.axis(PadAxis::LY) > 0xC0);
    set(MenuKey::Left, pad.down(PadButton::Left) || pad.axis(PadAxis::LX) < 0x40);
    set(MenuKey::Right, pad.down(PadButton::Right) || pad.axis(PadAxis::LX) > 0xC0);
    set(MenuKey::Confirm, pad.down(PadButton::Circle) || pad.down(PadButton::Cross));
    set(MenuKey::Cancel, pad.down(PadButton::Triangle) || pad.down(PadButton::Square));
    set(MenuKey::Start, pad.down(PadButton::Start));
    set(MenuKey::Select, pad.down(PadButton::Select));
    set(MenuKey::L1, pad.down(PadButton::L1));
    set(MenuKey::R1, pad.down(PadButton::R1));
    set(MenuKey::L2, pad.down(PadButton::L2));
    set(MenuKey::R2, pad.down(PadButton::R2));
    return k;
}

std::unique_ptr<Screen> make_suspended_gt3menu_screen(const menu::flow::GameRequest& request) {
    return std::make_unique<Gt3MenuScreen>(false, request);
}

GT3R_REGISTER_SCREEN(gt3menu, "gt3menu", "Game menus (interactive)",
                     "Navigate GT3's own menus: title, arcade, GT mode and options.", 15,
                     [] { return std::make_unique<Gt3MenuScreen>(); });
GT3R_REGISTER_SCREEN(language, "language", "Language page",
                     "PAL discs: the game's language page, then the opening movie and title menu.", 16,
                     [] { return std::make_unique<Gt3MenuScreen>(true); });

} // namespace gt3r
