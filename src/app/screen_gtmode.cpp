// GT Mode in the app: installs the GT-mode menu bindings (game/gt_mode_menu.h)
// so the interactive menus (gt3r --screen gt3menu) run the career, and adds
// a developer overview of the GT-mode save (gt3r --screen gtmode): credits,
// day, garage with condition, license medals and series progress.

#include "app/app.h"
#include "app/disc_text.h"
#include "app/menu_table.h"
#include "formats/model/wheel_spec.h"
#include "app/screen_registry.h"
#include "game/gt_mode_menu.h"
#include "game/gt_save.h"
#include "base/frame_clock.h"
#include "base/log.h"
#include "formats/model/car_model.h"
#include "formats/text/charset.h"
#include "menu/flow/gt_mode_hooks.h"
#include "menu/flow/menu_set.h"
#include "platform/render_scale.h"
#include "race/backend.h"
#include "render/prize_view.h"
#include "render/showroom.h"
#include "sim/car_spec.h"
#include "render/view3d.h"
#include "vfs/vfs.h"

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>

namespace gt3r {

namespace {

// 3D models in the GT-mode menus: the "car_render_*" widgets (the car turning
// slowly on a turntable) and the prize models (the wheel shop's tiles are 2D art).
// Each model is drawn through RGBA textures so the page's art shows around it (View3D itself
// composites opaquely).
class MenuModelRenderer {
public:
    void draw(App& app, SDL_Renderer* r, const menu::Element& e, const SDL_FRect& box, float alpha,
              const std::string& page, const menu::MenuImage* image, menu::MenuCanvas* canvas) {
        (void)alpha;
        if (!app.gpu() || !app.vfs()) return;
        frame_ = app.frame();
        canvas_ = canvas && canvas->on() ? canvas : nullptr;
        // The car renders' own image (car_render_* widgets, the arcade pickers' "car" element) is
        // the showroom's reflection map.
        SDL_GPUTexture* env = env_map(app, image);
        // Presentations with a prize model (license card, championship trophy): the .prm
        // scene with its own camera and animation over the whole page.
        if (e.widget_class && *e.widget_class == "render_model") {
            int serial = 0;
            float fade = 0;
            std::string path = game::presentation_model(page, &serial, &fade);
            if (!path.empty()) {
                const bool mini = page == "arcade_mini" || page == "gtmode_mini" || page == "consolation_prize";
                draw_prize(app, r, e, box, path, serial, fade, page == "trophy_get", mini);
                return;
            }
        }
        // The prize car page: GT3's carousel of the set's candidates and its roulette over the
        // whole frame (game::car_get_scene); the widget's own image is the floor light.
        if (e.widget_class && *e.widget_class == "render_model" && page == "car_get") {
            draw_car_get(app, r, e, placed(box), image);
            return;
        }
        std::string car, wheel;
        int paint = 0;
        // Concept's prize car page: the car won, over the whole page (the "purchased" showroom: no floor mirror).
        if (e.widget_class && *e.widget_class == "render_model" && page == "concept_car_get") {
            if (!game::car_for_widget(page, *e.widget_class, car, paint)) return;
            const ShowroomCamera& cam = showroom_camera(app, "buycar");
            const float sx = box.w / std::max(e.w, 1.0f), sy = box.h / std::max(e.h, 1.0f);
            const SDL_FRect whole{box.x - e.x * sx, box.y - (448 - e.y - e.h) * sy, 640 * sx, 448 * sy};
            if (const Loaded* m = this->car(app, car, paint, wheel); m && cam.valid)
                showroom(app, r, placed(whole), *m, "conceptget:" + car + "#" + std::to_string(paint), cam, -1, 0, true, 1.0f, env, 4);
            return;
        }
        // Arcade car pickers ("ar/select_car:<entry>"): the entry's car, turning, in the
        // area above the icon strip.
        if (size_t colon = page.find(':'); colon != std::string::npos && page.rfind("ar/", 0) == 0) {
            std::string entry = page.substr(colon + 1);
            // "%<player>": the 2 Player car page (split showroom, player 2 mirrored).
            int player = -1;
            if (size_t pc = entry.find('%'); pc != std::string::npos) {
                player = std::atoi(entry.c_str() + pc + 1);
                entry.resize(pc);
            }
            // "@<frames>": menu frames since the car appeared (drives the intro exactly).
            int frame = -1;
            if (size_t at = entry.find('@'); at != std::string::npos) {
                frame = std::atoi(entry.c_str() + at + 1);
                entry.resize(at);
            }
            if (size_t hash = entry.find('#'); hash != std::string::npos) {
                paint = std::atoi(entry.c_str() + hash + 1);
                entry.resize(hash);
            }
            car = game::arcade_entry_car(entry);
            // Garage classes: the garage car's own paint and wheel.
            if (const game::GarageCar* gc = game::arcade_garage_car(entry)) {
                paint = gc->color;
                wheel = gc->wheel;
            }
            const Loaded* m = car.empty() ? nullptr : this->car(app, car, paint, wheel);
            if (m && player >= 0) {
                // menu/showroom_split.fbi; player 2 mirrored.
                const ShowroomCamera& split = showroom_camera(app, "split");
                showroom(app, r, placed(box), *m, entry, player == 1 ? mirrored(split) : split, frame, player + 1,
                         false, 1, env, 2);
            } else if (m) {
                const bool compulsory = page.rfind("ar/select_compulsory", 0) == 0;
                showroom(app, r, placed(box), *m, entry, showroom_camera(app, compulsory ? "compulsory" : "single"),
                         frame, 0, false, 1, env, compulsory ? 2 : 4);
            }
            return;
        }
        float dirt = 0;
        if (!e.widget_class || !game::car_for_widget(page, *e.widget_class, car, paint, &wheel, &dirt)) return;
        const Loaded* m = this->car(app, car, paint, wheel);
        if (!m) return;
        // Where the car goes, in menu units from the top-left (the widgets cover the
        // whole page or, on the prize screen, only mark a spot).
        SDL_FRect area = box;
        float zoom = 1.2f;
        auto menu_rect = [&](float x, float y, float rw, float rh) {
            float sx = box.w / e.w, sy = box.h / e.h;
            float x0 = box.x - e.x * sx, y0 = box.y - (448 - e.y - e.h) * sy;
            return SDL_FRect{x0 + x * sx, y0 + y * sy, rw * sx, rh * sy};
        };
        // Every car render is a showroom over the whole page with its .fbi camera and lights:
        // car_render_from dealer (every dealer car page), _buy buycar (the "purchased"
        // popup, no floor mirror), _garage garage, _wheel wheel, _wheel_shop wheelshop,
        // _car_wash carwash, _oil_change oilchange.
        if (e.w > 0 && e.h > 0 && *e.widget_class != "render_model") {
            static const std::map<std::string, std::string> kKind = {
                {"car_render_buy", "buycar"},       {"car_render_garage", "garage"},
                {"car_render_wheel", "wheel"},      {"car_render_wheel_shop", "wheelshop"},
                {"car_render_car_wash", "carwash"}, {"car_render_oil_change", "oilchange"},
                {"car_render_from", "dealer"}};
            auto k = kKind.find(*e.widget_class);
            std::string kind = k != kKind.end() ? k->second : page.rfind("cd/", 0) == 0 ? "dealer" : "garage";
            const ShowroomCamera& cam = showroom_camera(app, kind);
            if (cam.valid) {
                // GT-mode kinds: the fast (k = 8) intro fade; a dirty car reflects less (1 - dirt).
                // A wheel change keeps the camera. The car wash spins its car (game::car_wash_spin).
                const game::CarWashSpin spin = game::car_wash_spin();
                showroom(app, r, placed(menu_rect(0, 0, 640, 448)), *m, kind + ":" + car + "#" + std::to_string(paint),
                         cam, -1, 0, true, 1.0f - dirt, env, 4, kind == "carwash" ? &spin : nullptr);
                return;
            }
        }
        if (e.w > 0 && e.h > 0) {
            if (*e.widget_class == "car_render_from") {
                area = menu_rect(0, 40, 640, 250); // dealer: above the price and paint row
                zoom = 0.9f;
            }
        }
        render(app, r, area, *m, zoom, 0.22f);
    }

private:
    struct Loaded {
        std::unique_ptr<render::GpuModel> model;
        std::unique_ptr<render::GpuModel> shadow; // node 6 on the floor (null when the file has none)
        float bmin[3]{}, bmax[3]{};
    };
    struct Targets {
        SDL_Texture* tex = nullptr;
        int used = 0; // App::frame of the last use
    };
    // Offscreen 2D targets by size. The car's box changes size every frame while it zooms to
    // the next car, so a size unused for 8 frames is freed (otherwise every size of every zoom
    // stayed allocated).
    Targets& targets_for(std::map<std::pair<int, int>, Targets>& m, int w, int h) {
        prune_targets(m, frame_);
        Targets& t = m[{w, h}];
        t.used = frame_;
        return t;
    }

    // A model's rectangle in the pixels it is drawn in (the canvas's picture when it has one).
    SDL_FRect placed(const SDL_FRect& box) const { return canvas_ ? canvas_->to_picture(box) : box; }
    // The rectangle's width / height in the game's pixels, which its cameras are made for.
    float game_aspect(const SDL_FRect& page) const {
        const float a = page.w / std::max(page.h, 1.0f);
        return canvas_ ? a * canvas_->scale_y() / canvas_->scale_x() : a;
    }
    // A car's floor shadow at `t`: drawn whole before the cars' opaque meshes (it writes no
    // depth, so the body and wheels drawn after it cover it, as in GT3).
    static render::DrawItem shadow_item(const render::GpuModel* shadow, const render::Mat4& t) {
        render::DrawItem it{shadow, t, 0};
        it.in_order = true;
        return it;
    }
    // While it lives the canvas's picture is the render target.
    struct InPicture {
        menu::MenuCanvas* canvas;
        SDL_Renderer* r;
        InPicture(menu::MenuCanvas* c, SDL_Renderer* rr) : canvas(c), r(rr) {
            if (canvas) canvas->model_begin(r);
        }
        ~InPicture() {
            if (canvas) canvas->model_end(r);
        }
    };

    using ShowroomCamera = render::ShowroomCamera;
    const ShowroomCamera& showroom_camera(App& app, const std::string& kind) {
        auto it = cameras_.find(kind);
        if (it != cameras_.end()) return it->second;
        ShowroomCamera& c = cameras_[kind];
        if (std::optional<Bytes> f = app.vfs()->read("menu/showroom_" + kind + ".fbi")) c = render::parse_showroom_camera(*f);
        return c;
    }
    static ShowroomCamera mirrored(const ShowroomCamera& c) { return render::mirrored(c); }
    static render::DrawOptions showroom_options(const ShowroomCamera& cam, const render::Mat4& view,
                                                bool mirror = false, SDL_GPUTexture* env = nullptr,
                                                float reflect = 1) {
        return render::showroom_options(cam, view, mirror, env, reflect);
    }

    // `frame` >= 0: the menu's frame count since the car appeared (steps the intro by menu
    // frames); else real time.
    // `passes`: the car's accumulation passes (4; 2 for the
    // split and compulsory showrooms).
    // `spin`: the car wash's pushes of the turntable (one kWashSpinPush of yaw acceleration per
    // step until all the pushes so far are applied).
    void showroom(App& app, SDL_Renderer* r, const SDL_FRect& page, const Loaded& m, const std::string& entry,
                  const ShowroomCamera& cam, int frame = -1, int slot = 0, bool fast_fade = false, float reflect = 1,
                  SDL_GPUTexture* env = nullptr, int passes = 4, const game::CarWashSpin* spin = nullptr) {
        Showroom& show_ = shows_[slot];
        if (!cam.valid) return;
        // Phones and tablets: one pass (MSAA still smooths the edges) and so one mirror pass,
        // 3 renders a frame instead of 10. Each pass is its own small 3D render, submit and
        // composite, which a tile-based mobile GPU pays for in full (5 fps on a Galaxy A15).
        // At the screen's resolution the passes' part of a game pixel has nothing left to add.
        if (platform::is_mobile() || canvas_) passes = 1;
        // A new car, or the same car shown anew (its menu frame count restarted: back on the
        // page after a race, or back from the class row): the intro starts over. Keeping the
        // old state held the camera still until the new count caught up with the old one.
        if (show_.key != entry || (frame >= 0 && frame < show_.frames + show_.load_wait)) {
            show_ = Showroom{};
            show_.key = entry;
            show_.look[0] = cam.key(0x34), show_.look[1] = cam.key(0x35), show_.look[2] = cam.key(0x36);
            show_.ticks = frame_clock::now_ns();
            show_.yaw = cam.key(0x3E);
            show_.elev = cam.key(0x3D);
            show_.dist = cam.key(0x3F);
            if (spin) show_.spin_serial = spin->serial, show_.spin_pushes = spin->pushes; // (pushes before it: gone)
        }
        if (spin && spin->serial != show_.spin_serial) show_.spin_serial = spin->serial, show_.spin_pushes = 0;
        u64 now = frame_clock::now_ns();
        double dt = double(now - show_.ticks) / 1e9;
        show_.ticks = now;
        int steps = dt < 0.001 ? 1 : std::min(30, int(dt * 60.0 + 0.5));
        if (frame >= 0) steps = std::clamp(frame - show_.frames - show_.load_wait, 0, 600);
        // The car loads asynchronously first (about 25 frames on a CD, M): nothing is drawn
        // and the camera intro waits until then.
        constexpr int kLoadFrames = 25;
        for (int i = 0; i < steps; ++i) {
            if (show_.load_wait < kLoadFrames) {
                ++show_.load_wait;
                continue;
            }
            // The MenuCarCamera integrator: v += a / 60, v -= v c / 60, x += v / 60.
            auto spring = [](float& x, float& v, float target, float k, float c) {
                v += (target - x) * k / 60.0f;
                v -= v * c / 60.0f;
                x += v / 60.0f;
            };
            spring(show_.dist, show_.dist_v, cam.key(0x44), cam.key(0x45), cam.key(0x46));
            for (int a = 0; a < 3; ++a) spring(show_.look[a], show_.look_v[a], cam.key(0x38 + a), cam.key(0x3B), cam.key(0x3C));
            float push = 0;
            if (spin && show_.spin_pushes < spin->pushes) push = game::kWashSpinPush, ++show_.spin_pushes;
            show_.yaw_v += (cam.key(0x42) + push) / 60.0f;
            show_.yaw_v -= show_.yaw_v * cam.key(0x43) / 60.0f;
            show_.yaw += show_.yaw_v / 60.0f;
            show_.elev_v += cam.key(0x41) / 60.0f;
            show_.elev_v -= show_.elev_v * cam.key(0x43) / 60.0f;
            show_.elev += show_.elev_v / 60.0f;
            ++show_.frames;
        }
        if (!view_) view_ = std::make_unique<render::View3D>(*app.gpu());
        view_used_ = frame_;
        // The game's yaw in degrees: 180 = in front of the car (the timed reference shows it
        // head-on ~2 s after entry), 90 = the side, nose to the right (~6 s).
        const float yaw = show_.yaw * 3.14159265f / 180.0f;
        const float pitch = -show_.elev * 3.14159265f / 180.0f;
        const render::Vec3 target{show_.look[0], show_.look[1], show_.look[2]};
        const render::Vec3 eye = target + render::Vec3{std::sin(yaw) * std::cos(pitch), std::sin(pitch),
                                                       std::cos(yaw) * std::cos(pitch)} * show_.dist;
        render::Mat4 view = render::look_at(eye, target, {0, 1, 0});
        if (cam.key(0x47) != 0 || cam.key(0x48) != 0 || cam.key(0x49) != 0 || cam.key(0x4A) != 0) {
            const float d2r = 3.14159265f / 180.0f;
            view = render::translate({cam.key(0x47), cam.key(0x48), 0}) * render::rotate_y(cam.key(0x4A) * d2r) *
                   render::rotate_x(cam.key(0x49) * d2r) * view;
        }
        const float aspect = game_aspect(page);
        const float vfov = 2.0f * std::atan(std::tan(cam.key(0x4B) * 0.5f * 3.14159265f / 180.0f) / aspect);
        render::Mat4 proj = render::perspective(vfov, aspect, 0.1f, 1000.0f);
        proj.at(1, 1) /= 1.098f; // the game's vertical aspect fix (as in the race)
        if (show_.load_wait < kLoadFrames) return;
        InPicture in_picture(canvas_, r);
        // The floor reflection: the car mirrored about the floor, added at 0.65 x the intro
        // fade (first visible 5 frames after loading, full after 88), drawn first.
        // The intro fade spring: k = 2 (arcade kinds, full after 88 frames) or k = 8 (the GT-mode
        // car_render kinds, full after 38 frames); first visible about 5 frames after loading.
        const float fade_end = fast_fade ? 38.0f : 88.0f;
        const float fade = std::clamp(float(show_.frames - 5) / (fade_end - 5.0f), 0.0f, 1.0f);
        // Accumulation anti-aliasing: every pass is drawn with the projection
        // shifted by the OpenGL jitter table entry x 0.6 game pixels and averaged (pass i at
        // weight 1 / (i + 1)); the floor mirror takes 2 passes (1 for the 2-pass kinds and
        // while the intro fade is under 0.8). (M: the original also re-orders the passes
        // while the car fades in; not reproduced.)
        auto jittered = [&](SDL_Renderer* rr, SDL_Texture* target, int w, int h, int n, auto&& draw_pass) {
            static const float kJ2[2][2] = {{0.25f, 0.75f}, {0.75f, 0.25f}};
            static const float kJ4[4][2] = {{0.375f, 0.25f}, {0.125f, 0.75f}, {0.875f, 0.25f}, {0.625f, 0.75f}};
            SDL_Texture*& tmp = targets_for(pass_tex_, w, h).tex;
            if (n > 1 && !tmp) tmp = SDL_CreateTexture(rr, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
            if (!tmp) n = 1;
            const float px = 0.6f * float(w) / 640.0f, py = 0.6f * float(h) / 448.0f;
            for (int i = 0; i < n; ++i) {
                const float* j = n == 4 ? kJ4[i] : n == 2 ? kJ2[i] : nullptr;
                render::Mat4 pj = proj;
                if (j) {
                    pj.at(0, 2) -= 2.0f * (j[0] - 0.5f) * px / float(w);
                    pj.at(1, 2) -= 2.0f * (j[1] - 0.5f) * py / float(h);
                }
                if (i == 0) {
                    draw_pass(pj);
                    continue;
                }
                SDL_SetRenderTarget(rr, tmp);
                clear_picture(rr);
                draw_pass(pj);
                SDL_SetRenderTarget(rr, target);
                accumulate(rr, tmp, 1.0f / float(i + 1));
            }
        };
        const int mirror_passes = passes <= 2 || fade < 0.8f ? 1 : 2;
        if (entry.rfind("buycar:", 0) != 0) // car_render_buy draws no floor mirror
        add_mirror(r, page, 0.65f * fade * std::clamp(reflect, 0.0f, 1.0f), [&](int w, int h) {
            render::DrawOptions o = showroom_options(cam, view, true, env, reflect);
            o.repeated = canvas_ != nullptr;
            o.clear[0] = o.clear[1] = o.clear[2] = 0;
            o.clear[3] = 1;
            o.mod_shaders = render::DrawOptions::ShaderMods::Off;
            // The game mirrors with (1, -1, 1); we use (-1, -1, 1), a rotation, so the faces
            // keep their winding and lighting (the body is left / right symmetric).
            render::DrawItem it{m.model.get(), render::scale({-1, -1, 1}), 0};
            jittered(r, SDL_GetRenderTarget(r), w, h, mirror_passes, [&](const render::Mat4& pj) {
                view_->draw(r, SDL_FRect{0, 0, float(w), float(h)}, view, pj, eye, {it}, o);
            });
        });
        composite(r, page, [&](SDL_Texture* tex, int w, int h) {
            render::DrawOptions o = showroom_options(cam, view, false, env, reflect);
            o.repeated = canvas_ != nullptr;
            picture_options(o);
            render::View3D& v = *view_;
            // GT3 draws the floor shadow (node 6, colour bias 0 and scale 1: its own texture and
            // vertex colours) in every car pass, before the body, and never in the mirror.
            std::vector<render::DrawItem> items;
            if (m.shadow) items.push_back(shadow_item(m.shadow.get(), {}));
            items.push_back({m.model.get(), {}, 0});
            jittered(r, tex, w, h, passes, [&](const render::Mat4& pj) {
                v.draw(r, SDL_FRect{0, 0, float(w), float(h)}, view, pj, eye, items, o);
            });
        }, fade);
    }

    // The prize car page (gt_mode §10.1): every candidate on the carousel at its place and
    // heading, a floor light under each (the page's hit-mark image), drawn through the page's
    // own camera (CarGetMenuCamera: the eye and look-at springs, a 40-degree horizontal field of
    // the 640 x 448 frame, the game's 1.098 vertical aspect fix).
    void draw_car_get(App& app, SDL_Renderer* r, const menu::Element& e, const SDL_FRect& box,
                      const menu::MenuImage* image) {
        game::CarGetScene sc;
        if (!game::car_get_scene(sc) || sc.cars.empty()) return;
        SDL_FRect page = box;
        if (e.w > 0 && e.h > 0) {
            const float sx = box.w / e.w, sy = box.h / e.h;
            page = SDL_FRect{box.x - e.x * sx, box.y - (448 - e.y - e.h) * sy, 640 * sx, 448 * sy};
        }
        // Every model of the frame in the cache at once (up to four candidates).
        std::vector<std::string> keys;
        for (const game::CarGetScene::Car& c : sc.cars) keys.push_back(c.car + "#" + std::to_string(c.paint) + "#");
        size_t missing = 0;
        for (const std::string& k : keys) missing += cars_.count(k) ? 0 : 1;
        const size_t cap = std::max<size_t>(platform::is_mobile() ? 3u : 13u, keys.size() + 1);
        if (cars_.size() + missing > cap) cars_.clear();
        std::vector<const Loaded*> models;
        for (const game::CarGetScene::Car& c : sc.cars) models.push_back(this->car(app, c.car, c.paint, std::string(), cap));
        const render::Vec3 eye{sc.eye[0], sc.eye[1], sc.eye[2]}, look{sc.look[0], sc.look[1], sc.look[2]};
        const render::Mat4 view = render::look_at(eye, look, {sc.up[0], sc.up[1], sc.up[2]});
        const float aspect = game_aspect(page);
        const float d2r = 3.14159265f / 180.0f;
        const float vfov = 2.0f * std::atan(std::tan(game::CarGetScene::kHalfFov * d2r) / aspect);
        render::Mat4 proj = render::perspective(vfov, aspect, 0.1f, 1000.0f);
        proj.at(1, 1) /= 1.098f; // the game's vertical aspect fix
        // GT3 draws the cars the roulette is not on first, each with its floor light; then, with
        // the lit car, the page's background back over the frame at 1 - others (they fade out);
        // then the lit car's light and the lit car. Every car in black (colour scale 0) on the
        // carousel; the car won alone at the shade it lights up by.
        SDL_Texture* light = light_texture(r, image);
        const render::Mat4 vp = proj * view;
        auto project = [&](float x, float y, float z, SDL_FPoint& out) {
            const float cx = vp.at(0, 0) * x + vp.at(0, 1) * y + vp.at(0, 2) * z + vp.at(0, 3);
            const float cy = vp.at(1, 0) * x + vp.at(1, 1) * y + vp.at(1, 2) * z + vp.at(1, 3);
            const float cw = vp.at(3, 0) * x + vp.at(3, 1) * y + vp.at(3, 2) * z + vp.at(3, 3);
            if (cw < 0.01f) return false;
            out = {page.x + (cx / cw + 1) * 0.5f * page.w, page.y + (1 - cy / cw) * 0.5f * page.h};
            return true;
        };
        auto draw_light = [&](const game::CarGetScene::Car& c, float opacity) {
            const float a = std::clamp(c.light * opacity, 0.0f, 1.0f);
            if (!light || a <= 0) return;
            // The unit square scaled by half the spacing, just under the car.
            static const float kCorner[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
            static const float kUv[4][2] = {{0, 0}, {1, 0}, {0, 1}, {1, 1}};
            SDL_Vertex v[4];
            for (int k = 0; k < 4; ++k) {
                SDL_FPoint p;
                if (!project(c.x + kCorner[k][0] * sc.light_half, c.y + sc.light_y, c.z + kCorner[k][1] * sc.light_half, p))
                    return;
                v[k].position = p;
                v[k].color = SDL_FColor{1, 1, 1, a};
                v[k].tex_coord = SDL_FPoint{kUv[k][0], kUv[k][1]};
            }
            static const int kIdx[6] = {0, 1, 2, 1, 3, 2};
            SDL_RenderGeometry(r, light, v, 4, kIdx, 6);
        };
        if (!view_) view_ = std::make_unique<render::View3D>(*app.gpu());
        view_used_ = frame_;
        auto draw_cars = [&](bool lit, float opacity) {
            std::vector<render::DrawItem> items;
            for (size_t i = 0; i < sc.cars.size(); ++i) {
                const game::CarGetScene::Car& c = sc.cars[i];
                if (c.lit != lit || !models[i]) continue;
                const render::Mat4 at = render::translate({c.x, c.y, c.z}) * render::rotate_y(c.heading * d2r);
                // The floor shadow twice, as the page draws it (gt_mode §10.1): the showroom's
                // (colour bias 0, scale 1), then the race's contact shadow with its colour set to
                // black at alpha 1 (the same colours), lifted 2 cm.
                if (const render::GpuModel* sh = models[i]->shadow.get()) {
                    items.push_back(shadow_item(sh, at));
                    items.push_back(shadow_item(sh, at * render::translate({0, 0.02f, 0})));
                }
                render::DrawItem it{models[i]->model.get(), at, 0};
                it.tint = lit ? sc.shade : 0.0f;
                it.reflection_scale = it.tint;
                items.push_back(it);
            }
            if (items.empty() || opacity <= 0) return;
            composite(r, page, [&](SDL_Texture*, int w, int h) {
                render::DrawOptions o;
                o.repeated = canvas_ != nullptr;
                picture_options(o);
                view_->draw(r, SDL_FRect{0, 0, float(w), float(h)}, view, proj, eye, items, o);
            }, opacity);
        };
        InPicture in_picture(canvas_, r);
        for (const game::CarGetScene::Car& c : sc.cars)
            if (!c.lit) draw_light(c, sc.others);
        draw_cars(false, sc.others);
        for (const game::CarGetScene::Car& c : sc.cars)
            if (c.lit) draw_light(c, 1.0f);
        draw_cars(true, 1.0f);
    }

    // The page's hit-mark image as a 2D texture (the floor light), made once per image.
    SDL_Texture* light_texture(SDL_Renderer* r, const menu::MenuImage* image) {
        if (!image || image->rgba.empty() || !image->width || !image->height) return nullptr;
        if (light_image_ == image && light_tex_ && light_w_ == image->width && light_h_ == image->height) return light_tex_;
        light_w_ = image->width, light_h_ = image->height;
        if (light_tex_) SDL_DestroyTexture(light_tex_);
        light_tex_ = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, int(image->width),
                                       int(image->height));
        light_image_ = image;
        if (!light_tex_) return nullptr;
        SDL_UpdateTexture(light_tex_, nullptr, image->rgba.data(), int(image->width * 4));
        SDL_SetTextureBlendMode(light_tex_, SDL_BLENDMODE_BLEND);
        return light_tex_;
    }

    // The prize model of a presentation (render::PrizeView, shared with the race
    // result medals): restarted for every new presentation, animated in real time.
    void draw_prize(App& app, SDL_Renderer* r, const menu::Element& e, const SDL_FRect& page_box, const std::string& path,
                    int serial, float fade, bool trophy, bool mini = false) {
        prize_used_ = frame_;
        if (!prize_ || prize_path_ != path) {
            prize_.reset();
            prize_path_ = path;
            std::optional<Bytes> file = app.vfs()->read(path);
            if (!file) return;
            auto pv = std::make_unique<render::PrizeView>(*app.gpu());
            if (!pv->load(*file, path)) return;
            prize_ = std::move(pv);
            prize_serial_ = serial;
            prize_ticks_ = frame_clock::now_ns();
        }
        if (prize_serial_ != serial) {
            prize_->restart();
            prize_serial_ = serial;
            prize_ticks_ = frame_clock::now_ns();
        }
        // Screenshots: GT3R_GTMODE_PRIZE_FRAME=<n> skips the first n frames of the animation.
        if (prize_skip_ != serial) {
            prize_skip_ = serial;
            if (const char* env = std::getenv("GT3R_GTMODE_PRIZE_FRAME"))
                for (int i = std::atoi(env); i > 0; --i) prize_->tick(1.0 / 60);
        }
        // Real time, at most 0.1 s per call; menu frames stepped faster than real time
        // (scripted screenshots) still advance one 60 Hz frame each.
        u64 now = frame_clock::now_ns();
        double dt = double(now - prize_ticks_) / 1e9;
        prize_->tick(dt < 0.001 ? 1.0 / 60 : std::min(dt, 0.1));
        prize_ticks_ = now;
        // Phones and tablets: a model with depth of field stays in the page. Its passes at the
        // screen's resolution take a whole frame (a license card: 58 to 22 fps on a PowerVR BXM).
        if (platform::is_mobile() && prize_->focus() > 1) canvas_ = nullptr;
        const SDL_FRect box = placed(page_box);
        // The scene covers the page (the widget only marks a spot): the whole 640 x 448 frame.
        SDL_FRect area = box;
        if (e.w > 0 && e.h > 0) {
            float sx = box.w / e.w, sy = box.h / e.h;
            area = SDL_FRect{box.x - e.x * sx, box.y - (448 - e.y - e.h) * sy, 640 * sx, 448 * sy};
            // The championship trophy item draws 160 pixels left of centre (gt_mode §18, M).
            if (trophy) area.x -= 160 * sx;
            // Race prizes (MiniPrize): the cup appears smaller and higher than the .prm camera
            // over the full frame gives (M: fitted to the reference capture of the Sunday Cup
            // cup page: 0.86 x about the frame centre).
            if (mini) {
                const float k = 0.86f, cx = area.x + area.w * 0.5f, cy = area.y + area.h * 0.5f;
                area = SDL_FRect{cx - area.w * k * 0.5f, cy - area.h * k * 0.5f, area.w * k, area.h * k};
            }
        }
        // The game's multi-pass draw (gt_mode §18): license 6 passes, trophy 4, each with an
        // accumulation-AA sub-pixel offset and, when the file's focus distance A > 1, the eye
        // on a circle of the aperture radius around the axis (depth of field); the passes are
        // averaged (pass i weighted 1 / (i + 1)).
        static const float kJ4[4][2] = {{0.375f, 0.25f}, {0.125f, 0.75f}, {0.875f, 0.25f}, {0.625f, 0.75f}};
        static const float kJ6[6][2] = {{0.4646f, 0.4646f}, {0.1313f, 0.7979f}, {0.5353f, 0.8686f},
                                        {0.8686f, 0.5353f}, {0.7979f, 0.1313f}, {0.2020f, 0.2020f}};
        // At the screen's resolution only the depth of field needs the passes (as in showroom).
        const int passes = canvas_ && prize_->focus() <= 1 ? 1 : trophy ? 4 : 6;
        InPicture in_picture(canvas_, r);
        composite(
            r, area,
            [&](SDL_Texture* tex, int w, int h) {
                const float clear[4] = {0, 0, 0, 1};
                SDL_Texture*& tmp = targets_for(pass_tex_, w, h).tex;
                if (!tmp && passes > 1) tmp = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
                const float A = prize_->focus(), B = prize_->aperture();
                const float px_scale = float(w) / 640.0f / (canvas_ ? canvas_->scale_x() : 1.0f); // of a screen pixel
                for (int i = 0; i < passes; ++i) {
                    render::PrizeView::Pass ps;
                    const float* j = trophy ? kJ4[i] : kJ6[i];
                    if (passes > 1) ps.px = (j[0] - 0.5f) * px_scale, ps.py = (j[1] - 0.5f) * px_scale;
                    ps.aspect = game_aspect(area);
                    ps.repeated = canvas_ != nullptr;
                    ps.transmission = true;
                    if (A > 1) {
                        float th = float(i) * 6.2831853f / float(passes);
                        ps.ex = B * std::cos(th), ps.ey = B * std::sin(th), ps.focus = A;
                    }
                    if (i == 0 || !tmp) {
                        if (i > 0) break;
                        prize_->draw(r, SDL_FRect{0, 0, float(w), float(h)}, clear, &ps);
                        continue;
                    }
                    SDL_SetRenderTarget(r, tmp);
                    clear_picture(r);
                    prize_->draw(r, SDL_FRect{0, 0, float(w), float(h)}, clear, &ps);
                    SDL_SetRenderTarget(r, tex);
                    accumulate(r, tmp, 1.0f / float(i + 1));
                }
            },
            fade);
    }

    // Turntable render, composited exactly (composite: one transmission picture).
    void render(App& app, SDL_Renderer* r, const SDL_FRect& dst, const Loaded& m, float zoom, float pitch,
                float yaw = -1000, float ambient = -1, float fovy = 0.8f, int lights = 0) {
        if (!view_) view_ = std::make_unique<render::View3D>(*app.gpu());
        view_used_ = frame_;
        render::OrbitCamera cam;
        cam.frame(m.bmin, m.bmax);
        cam.distance *= zoom * std::tan(cam.fovy * 0.5f) / std::tan(fovy * 0.5f); // same framing, longer lens
        cam.fovy = fovy;
        cam.pitch = pitch;
        cam.yaw = yaw > -999 ? yaw : 0.6f + float(double(frame_clock::now_ns() / 1000000 % 18000) / 18000.0 * 6.283185307); // 1 turn / 18 s
        composite(r, dst, [&](SDL_Texture*, int w, int h) {
            render::DrawOptions o;
            (void)lights;
            picture_options(o);
            if (ambient >= 0) o.ambient = ambient;
            view_->draw(r, SDL_FRect{0, 0, float(w), float(h)}, cam, {{m.model.get(), {}, 0}}, o);
        });
    }

    // Draws a 3D picture once over black and adds it to the page scaled by `factor`
    // (GS ALPHA Cs x FIX + Cd).
    template <class Paint>
    void add_mirror(SDL_Renderer* r, const SDL_FRect& dst, float factor, Paint&& paint) {
        int w = int(dst.w + 0.5f), h = int(dst.h + 0.5f);
        if (w < 8 || h < 8 || factor <= 0) return;
        Targets& t = targets_for(targets_, w, h);
        if (!t.tex) t.tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
        if (!t.tex) return;
        SDL_Texture* prev = SDL_GetRenderTarget(r);
        SDL_BlendMode prev_blend = SDL_BLENDMODE_BLEND;
        SDL_GetRenderDrawBlendMode(r, &prev_blend);
        SDL_SetRenderTarget(r, t.tex);
        paint(w, h);
        SDL_FlushRenderer(r);
        SDL_SetRenderTarget(r, prev);
        SDL_SetRenderDrawBlendMode(r, prev_blend);
        static const SDL_BlendMode kAdd = SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ZERO,
            SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
        SDL_SetTextureBlendMode(t.tex, kAdd);
        Uint8 k = Uint8(std::clamp(factor, 0.0f, 1.0f) * 255 + 0.5f);
        SDL_SetTextureColorMod(t.tex, k, k, k);
        SDL_RenderTexture(r, t.tex, nullptr, &dst);
        SDL_SetTextureColorMod(t.tex, 255, 255, 255);
        SDL_FlushRenderer(r);
    }

    // Draws a 3D picture once (`paint(target, w, h)`, a transmission picture: picture_options)
    // and composites it onto the page in `dst`: page x (1 - coverage) + colour, both scaled by
    // `opacity` while it fades in. (GT3's models are not drawn with coverage alpha; the
    // transmission picture keeps what every blend, the floor shadow's multiply too, lets
    // through.)
    template <class Paint>
    void composite(SDL_Renderer* r, const SDL_FRect& dst, Paint&& paint, float opacity = 1.0f) {
        int w = int(dst.w + 0.5f), h = int(dst.h + 0.5f);
        if (w < 8 || h < 8) return;
        Targets& t = targets_for(targets_, w, h);
        if (!t.tex) t.tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
        if (!t.tex) return;
        SDL_Texture* prev = SDL_GetRenderTarget(r);
        SDL_BlendMode prev_blend = SDL_BLENDMODE_BLEND;
        SDL_GetRenderDrawBlendMode(r, &prev_blend); // clear_picture and accumulate change it
        SDL_SetRenderTarget(r, t.tex);
        clear_picture(r);
        paint(t.tex, w, h);
        SDL_FlushRenderer(r);
        SDL_SetRenderTarget(r, prev);
        SDL_SetRenderDrawBlendMode(r, prev_blend);
        const float o = std::clamp(opacity, 0.0f, 1.0f);
        SDL_SetTextureBlendMode(t.tex, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
        SDL_SetTextureColorModFloat(t.tex, o, o, o);
        SDL_SetTextureAlphaModFloat(t.tex, o);
        SDL_RenderTexture(r, t.tex, nullptr, &dst);
        SDL_SetTextureColorModFloat(t.tex, 1, 1, 1);
        SDL_SetTextureAlphaModFloat(t.tex, 1);
        SDL_FlushRenderer(r); // the target is reused by the next model of this frame
    }

    // A transmission picture of the page's models (render::DrawOptions::transmission).
    static void picture_options(render::DrawOptions& o) {
        o.clear[0] = o.clear[1] = o.clear[2] = 0;
        o.clear[3] = 1;
        o.transmission = true;
        o.mod_shaders = render::DrawOptions::ShaderMods::MenuCar;
    }
    // The render target before a picture goes in: black, alpha 1 (a transmission picture's alpha
    // lands as 1 x what it lets through, inverted: DrawOptions::transmission).
    static void clear_picture(SDL_Renderer* r) {
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
    }
    // One accumulation pass into the render target: target = lerp(target, pass, weight), every
    // channel (pictures with coverage alpha, and opaque ones).
    static void accumulate(SDL_Renderer* r, SDL_Texture* pass, float weight) {
        static const SDL_BlendMode kKeep = SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ZERO,
            SDL_BLENDFACTOR_ONE_MINUS_SRC_ALPHA, SDL_BLENDOPERATION_ADD);
        static const SDL_BlendMode kAdd = SDL_ComposeCustomBlendMode(
            SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD, SDL_BLENDFACTOR_ONE, SDL_BLENDFACTOR_ONE,
            SDL_BLENDOPERATION_ADD);
        const float k = std::clamp(weight, 0.0f, 1.0f);
        SDL_SetRenderDrawBlendMode(r, kKeep); // target x (1 - weight)
        SDL_SetRenderDrawColorFloat(r, 0, 0, 0, k);
        SDL_RenderFillRect(r, nullptr);
        SDL_SetTextureBlendMode(pass, kAdd); // + pass x weight
        SDL_SetTextureColorModFloat(pass, k, k, k);
        SDL_SetTextureAlphaModFloat(pass, k);
        SDL_RenderTexture(r, pass, nullptr, nullptr);
        SDL_SetTextureColorModFloat(pass, 1, 1, 1);
        SDL_SetTextureAlphaModFloat(pass, 1);
    }

    // The GPU copy of a showroom reflection map (a menu image), uploaded once per distinct
    // image (keyed by size and a sample of its pixels: the pages share two maps).
    SDL_GPUTexture* env_map(App& app, const menu::MenuImage* image) {
        if (!image || image->rgba.empty() || image->width < 16 || image->height < 16) return nullptr;
        u64 key = (u64(image->width) << 48) ^ (u64(image->height) << 32);
        for (size_t i = 0; i < image->rgba.size(); i += 997) key = key * 1099511628211ull ^ image->rgba[i];
        auto it = env_maps_.find(key);
        if (it != env_maps_.end()) return it->second;
        render::Uploader up(app.gpu()->device());
        SDL_GPUTexture* t = up.texture_rgba(image->width, image->height, image->rgba.data(), true);
        if (!up.submit()) t = nullptr;
        env_maps_[key] = t;
        return t;
    }

    // `cap`: the cache size (0 = the platform's; the prize car page needs room for all its
    // candidates in one frame and clears beforehand, draw_car_get).
    const Loaded* car(App& app, const std::string& car, int paint, const std::string& wheel, size_t cap = 0) {
        const bool per_pixel = app.per_pixel_reflections(); // (a changed setting builds the car again)
        std::string key = car + "#" + std::to_string(paint) + "#" + wheel + (per_pixel ? "#p" : "");
        if (auto it = cars_.find(key); it != cars_.end()) return it->second.model ? &it->second : nullptr;
        // Phones keep fewer of the detailed menu cars (Mali drivers spend ~185 KB per texture).
        if (cars_.size() >= std::max<size_t>(cap, platform::is_mobile() ? 3u : 13u)) cars_.clear();
        Loaded& l = cars_[key];
        const game::GtModeSession* s = game::gt_mode_session();
        if (!s) return nullptr;
        std::string model = s->gt().data().model(car);
        // Menu cars load menu/cars/<model> (e.g. the Miata there is the open roadster;
        // cars/day/ has the hardtop the race uses), the race files as a fallback.
        std::optional<Bytes> file = model.empty() ? std::nullopt : app.vfs()->read("menu/cars/" + model);
        const bool menu_model = file.has_value();
        if (!file && !model.empty()) file = app.vfs()->read("cars/day/" + model);
        if (!file) return nullptr;
        try {
            CarModelOptions opt;
            opt.lod = 0;
            opt.menu_tyres = true;
            opt.floor_shadow = true;
            opt.paint = paint;
            opt.frame_alpha_reflection = per_pixel;
            race::CarSetup setup = race::car_setup_from_database(s->gt().db(), car);
            opt.wheel_spec = setup.wheels;
            opt.body_mod = body_mod_for_car(s->gt().db(), car, paint, data::CarScene::Menu);
            std::optional<Bytes> wheel_file;
            // A fitted wheel: the menus load the detailed menu/wheel/<code> model,
            // the race wheel/<code>.
            if (!wheel.empty()) wheel_file = app.vfs()->read("menu/wheel/" + wheel);
            const bool menu_wheel = wheel_file.has_value();
            if (!wheel.empty() && !wheel_file) wheel_file = app.vfs()->read("wheel/" + wheel);
            else if (!opt.body_mod.wheel.empty()) wheel_file = app.vfs()->read("wheel/" + opt.body_mod.wheel);
            if (wheel_file) opt.wheel_override = *wheel_file;
            // A fitted wheel goes on all four; else a mod car's own rear rim, when it has one.
            if (!wheel.empty()) opt.body_mod.fit_wheel(wheel);
            else if (opt.body_mod.own_rear_wheel() && !opt.body_mod.wheel_rear.empty())
                if (auto rear = app.vfs()->read("wheel/" + opt.body_mod.wheel_rear))
                    opt.body_mod.rear_rim = std::make_shared<const Bytes>(std::move(*rear));
            // A menu rim with nothing to draw: the race's (a fitted wheel's wheel/<code>, else the car's).
            if (menu_wheel || (menu_model && !wheel_file))
                opt.stand_in_rim = [&app, model, rim = menu_wheel ? wheel : std::string()] {
                    return race_rim([&app](const std::string& p) { return app.vfs()->read(p); }, model, rim);
                };
            if (menu_model) // (a texture pack's picture for the race's tyre)
                opt.other_tyre = [&app, model = model] {
                    return race_tyre([&app](const std::string& p) { return app.vfs()->read(p); }, model);
                };
            scene::Model m = load_car_model(*file, opt, model);
            // The floor shadow (node 6) is drawn on its own, on the floor: it stays out of the
            // ride-height lift, the floor mirror and the car's framing (menus §9.5).
            auto is_shadow = [](const scene::Mesh& mesh) { return mesh.name == "node6"; };
            scene::Model shadow = scene::extract(m, is_shadow);
            std::erase_if(m.meshes, is_shadow);
            m.compute_bounds();
            if (!shadow.meshes.empty()) l.shadow = std::make_unique<render::GpuModel>(*app.gpu(), shadow);
            // Showroom pose: the body rides q (ride height, spec 0x5C) above the floor, the
            // wheels stay on it (wheel centres R - q below the body origin).
            if (auto spec = sim::build_car_spec(s->gt().db(), car)) {
                float q = spec->axle[0].ride_height;
                for (scene::Mesh& mesh : m.meshes)
                    if (mesh.name.rfind("wheel_", 0) != 0) mesh.transform[13] += q;
                m.bounds_max[1] += q;
            }
            l.model = std::make_unique<render::GpuModel>(*app.gpu(), m);
            std::copy(m.bounds_min, m.bounds_min + 3, l.bmin);
            std::copy(m.bounds_max, m.bounds_max + 3, l.bmax);
        } catch (const std::exception& ex) {
            LOG_WARN("gt mode: car %s: %s", car.c_str(), ex.what());
            l.model.reset();
            l.shadow.reset();
        }
        return l.model ? &l : nullptr;
    }

public:
    // Before a race: the models, views and targets kept between frames (the pages load them
    // again when drawn).
    // After each menu frame: the prize model and the 3D view no page drew for kIdleFrames (a
    // presentation that closed, a car page left), and targets unused for 8 frames. Their GPU
    // memory goes back at once instead of staying until the next race.
    void trim(App& app) {
        constexpr int kIdleFrames = 30;
        const int now = app.frame();
        if (prize_ && now - prize_used_ > kIdleFrames) {
            prize_.reset();
            prize_path_.clear();
        }
        if (view_ && now - view_used_ > kIdleFrames) view_.reset();
        for (auto* m : {&targets_, &pass_tex_}) prune_targets(*m, now);
    }
    static void prune_targets(std::map<std::pair<int, int>, Targets>& m, int now) {
        for (auto it = m.begin(); it != m.end();) {
            if (it->second.used < now - 8) {
                if (it->second.tex) SDL_DestroyTexture(it->second.tex);
                it = m.erase(it);
            } else {
                ++it;
            }
        }
    }

    void release(App& app) {
        cars_.clear();
        prize_.reset();
        prize_path_.clear();
        view_.reset();
        for (auto* m : {&targets_, &pass_tex_}) {
            for (auto& [size, t] : *m) {
                if (t.tex) SDL_DestroyTexture(t.tex);
            }
            m->clear();
        }
        if (app.gpu())
            for (auto& [key, t] : env_maps_)
                if (t) SDL_ReleaseGPUTexture(app.gpu()->device(), t);
        env_maps_.clear();
        if (light_tex_) SDL_DestroyTexture(light_tex_);
        light_tex_ = nullptr;
        light_image_ = nullptr;
    }

private:
    std::map<std::string, Loaded> cars_;
    SDL_Texture* light_tex_ = nullptr;           // the prize car page's floor light (light_texture)
    const menu::MenuImage* light_image_ = nullptr;
    u32 light_w_ = 0, light_h_ = 0;
    struct Showroom {
        std::string key;
        float yaw = 190, yaw_v = 0, elev = 0, elev_v = 0, dist = 2, dist_v = 0;
        float look[3] = {}, look_v[3] = {};
        int frames = 0;
        int load_wait = 0; // frames spent "loading" (the original's async car load)
        u64 ticks = 0;
        int spin_serial = 0, spin_pushes = 0; // the car wash whose pushes are applied, and how many
    };
    std::map<int, Showroom> shows_; // 0 single / dealer, 1 / 2 the 2 Player cars
    std::map<std::string, ShowroomCamera> cameras_;
    std::unique_ptr<render::PrizeView> prize_;
    std::map<std::pair<int, int>, Targets> pass_tex_; // multi-pass scratch targets
    int frame_ = 0; // App::frame of this draw
    int view_used_ = 0, prize_used_ = 0; // App::frame of the last draw with view_ / prize_ (trim)
    menu::MenuCanvas* canvas_ = nullptr; // of this draw, when its models go into the picture
    std::string prize_path_;
    int prize_serial_ = -1, prize_skip_ = -1;
    u64 prize_ticks_ = 0;
    std::map<std::pair<int, int>, Targets> targets_;
    std::unique_ptr<render::View3D> view_; // the models' pictures (and the showroom floor mirror)
    std::map<u64, SDL_GPUTexture*> env_maps_; // showroom reflection maps (env_map)
};

MenuModelRenderer& menu_models() {
    // Never destroyed: GPU objects must not outlive the app's GPU context at exit.
    static MenuModelRenderer* renderer = new MenuModelRenderer;
    return *renderer;
}

const bool gt_mode_hooks_installed = [] {
    game::install_gt_mode_menu();
    menu::flow::set_gt_mode_widget_drawer([](App& app, SDL_Renderer* r, const menu::Element& e, const SDL_FRect& box,
                                             float alpha, const std::string& page, const menu::MenuImage* image,
                                             menu::MenuCanvas* canvas) {
        menu_models().draw(app, r, e, box, alpha, page, image, canvas);
    });
    menu::flow::set_gt_mode_widget_release([](App& app) { menu_models().release(app); });
    menu::flow::set_gt_mode_widget_trim([](App& app) { menu_models().trim(app); });
    return true;
}();

class GtModeScreen : public Screen {
public:
    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool clickable(float x, float y) const override { return back_.contains(x, y); }
    void cancel_contact() override { pointer_.clear(); garage_.stop(); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }
    void update(App& app, double dt) override {
        if (!init_) init(app);
        const auto& m = app.menu();
        if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return app.pop();
        garage_.tick(dt);
        info_.tick(dt);
        for (const auto& a : pointer_.take()) {
            if (a.kind == MenuAction::Kind::Back || (a.kind == MenuAction::Kind::Click && back_.contains(a.x, a.y))) return app.pop();
            garage_.input(a);
            info_.input(a);
        }
        const int step = m.vertical() + (m.pressed(PadButton::L1) ? -5 : m.pressed(PadButton::R1) ? 5 : 0);
        if (step) garage_.jump(garage_.offset() + step * 52);
        if (m.horizontal()) info_.page(m.horizontal());
    }

    void render(App&, Ui& ui) override {
        menu_header(ui, "GT Mode save", path_, &back_);
        const auto body = menu_body(ui);
        const auto& p = ui.palette();
        if (!gt_) return menu_note(ui, body, error_.empty() ? "Loading..." : error_, !error_.empty());
        const game::GameState& s = gt_->state();
        const float w = std::floor(body.w * 0.38f);
        info_.begin({body.x, body.y, w, body.h}, "Career");
        info_.fact("Credits", game::format_credits(s.credits) + " Cr.");
        info_.fact("Day", std::to_string(s.day));
        info_.fact("Races", std::to_string(s.races));
        info_.fact("Wins", std::to_string(s.wins));
        info_.fact("Prize money", game::format_credits(s.prize_money) + " Cr.");
        info_.fact("Completion", gt_->completion_text());
        int won = 0;
        for (const auto& [code, pos] : s.race_best) won += pos == 0;
        info_.fact("Races won", std::to_string(won) + " / " + std::to_string(gt_->data().race_codes.size()));
        info_.fact("Prize cars", std::to_string(s.prize_cars));
        info_.fact("Wheels", std::to_string(s.wheels.size()));
        for (int l = 0; l < game::kLicenseCount; ++l) {
            std::string marks;
            for (int t = 0; t < 8; ++t) {
                const auto m = s.license_tests[size_t(l * 8 + t)].medal;
                marks += m == game::Medal::Gold ? 'G' : m == game::Medal::Silver ? 'S' : m == game::Medal::Bronze ? 'B' : '-';
            }
            info_.fact(game::license_name(game::License(l)), marks);
        }
        info_.draw(ui);
        const UiRect top{body.x + w + 4, body.y, body.w - w - 4, 35};
        ui.fill(top.x, top.y, top.w, top.h, p.chrome);
        ui.label(inset(top, 12), "Garage   /   " + std::to_string(s.garage.size()), 18, p.ink, 0, FontFace::Title);
        const UiRect pane{top.x, top.bottom(), top.w, body.h - top.h};
        garage_.layout(pane, 52 * float(s.garage.size()), 52);
        ui.fill(pane.x, pane.y, pane.w, pane.h, p.paper);
        if (s.garage.empty()) ui.label(inset(pane, 14), "No cars in this save", 16, p.faint);
        menu_footer(ui, "{Up/Down} Garage   {Left/Right} Career   {Triangle} Back");
        MenuClip clip(ui, pane);
        for (int i = garage_.first(); i < std::min(int(s.garage.size()), garage_.end()); ++i) {
            const auto& c = s.garage[size_t(i)];
            const auto* car = gt_->db().car(c.car);
            const auto r = garage_.row(i);
            const bool active = i == s.ride;
            if (active) ui.fill(r.x, r.y, 4, r.h, p.primary);
            const std::string name = car && !car->latin_name.empty() ? text::game_text_for_ui(car->latin_name, &jis_) : c.car;
            ui.label({r.x + 12, r.y, r.w - 109, 27}, name, 16, active ? p.key : p.text);
            ui.label({r.right() - 100, r.y, 86, 27}, gt_->power_text(gt_->power_ps(c), " "), 16, p.text, 1);
            char info[160];
            std::snprintf(info, sizeof(info), "%.1f km    Power x%.3f    Sell %s Cr.%s", c.cond.odometer_m / 1000.0,
                          double(game::GtMode::engine_factor(c.cond)), game::format_credits(gt_->sell_price(c)).c_str(),
                          c.origin.empty() ? "" : "    Prize");
            ui.label({r.x + 12, r.y + 24, r.w - 24, 24}, info, 14, p.faint);
            ui.fill(r.x, r.bottom() - 1, r.w, 1, p.line);
        }
        garage_.draw(ui, true);
    }

private:
    void init(App& app) {
        init_ = true;
        if (!app.vfs()) {
            error_ = "No disc loaded";
            return;
        }
        auto data = std::make_shared<game::GtData>();
        if (!data->load(menu::flow::vfs_reader(*app.vfs()))) {
            error_ = data->error();
            return;
        }
        gt_ = std::make_unique<game::GtMode>(data);
        game::ensure_gt_mode_session(menu::flow::vfs_reader(*app.vfs())); // this disc's region's saves
        jis_ = disc_characters(*app.vfs());
        path_ = game::current_save_path();
        std::string err;
        if (auto st = game::read_save(path_, &err)) gt_->state() = std::move(*st);
        else path_ += " (none: new game)";
    }

    bool init_ = false;
    std::unique_ptr<game::GtMode> gt_;
    std::string path_, error_;
    UiRect back_{};
    PointerInput pointer_;
    MenuScroll garage_;
    MenuInfo info_;
    text::JisTable jis_;
};

} // namespace

GT3R_REGISTER_SCREEN(gtmode, "gtmode", "GT Mode save", "Overview of the GT-mode career save.", 16,
                     [] { return std::make_unique<GtModeScreen>(); });

} // namespace gt3r
