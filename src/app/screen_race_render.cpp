// render_drive(): the 3D views (1P, 2P split, original 4:3 frame), the draw items
// (course, cars, ghost, smoke, pylons), reflections (env cube, wet road), mirrors, sun and
// lamp glows, the HUD data, and the results / licence / time-trial overlays over the race.
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"
#include "app/overlay_draw.h"
#include "app/disc_text.h"
#include "overlay/car_sheet.h"
#include "race/course_sheet.h"
#include "sim/exact/tick.h"

#include <limits>
#include "base/frame_clock.h"
#include "platform/render_scale.h"
#include "race/car_icon_camera.h"
#include "render/replay_depth.h"

namespace gt3r::race_screen {

// The car a view's reflection map is built around (GT3: the race's view car, the camera view's
// target, race +0x8000+0x16D8, presentation §O): player 2's for the 2P lower / right half, else
// the car the camera follows (a replay's or demonstration's followed opponent, or the player's).
RaceScreen::MapCar RaceScreen::env_map_car(bool p2) const {
    if (p2) return {render_state2_, 1};
    const RaceField* f = exact_field();
    if (f && field_ && replay_focus_ >= 0 && replay_focus_ < f->opponents())
        return {opponent_view_state(replay_focus_),
                2 + size_t(replay_focus_)};
    return {render_state_, 0};
}

void RaceScreen::shader_game(render::DrawOptions& opt, bool p2) const {
    using Inputs = render::ModShaders;
    auto* mods = app_ && app_->gpu() ? app_->gpu()->mod_shaders() : nullptr;
    if (!mods || !opt.allows_mod_shaders() || !mods->ready()) return;
    const auto& camera = p2 ? camera2_ : camera_;
    if (mods->needs_continuity()) {
        const auto shot = camera.shot();
        // Snaps cover seek, restart and respawn even when the selected camera stays the same.
        opt.shader_cut = u64(camera.snaps());
        for (int part : {int(shot.mode), shot.tv, shot.record, shot.serial, int(shot.intro), int(shot.back),
                         shot.custom, replay_focus_, int(replaying_ || demo_), int(photo_.has_value()),
                         int(scrubber_.picture_held())})
            opt.shader_cut = opt.shader_cut * 16777619u ^ u32(part);
    }
    const u32 inputs = mods->view_inputs();
    if (!(inputs & (Inputs::Game & ~Inputs::Mirror))) return;
    auto& game = opt.shader_game.emplace();
    if (inputs & Inputs::Mode) game.mode = replaying_ || demo_ ? 2 : 1;
    if (inputs & Inputs::Photo) game.photo = photo_.has_value();
    if (inputs & Inputs::Camera) game.camera = float(camera.mode());
    if ((inputs & Inputs::Track) && size_t(course_sel_) < courses_.size()) {
        game.track = 2166136261u;
        for (char ch : courses_[size_t(course_sel_)].label) game.track = (game.track ^ u8(ch)) * 16777619u;
    }
    if (!(inputs & (Inputs::Car | Inputs::HasCar | Inputs::Vehicle | Inputs::Controls))) return;
    const MapCar car = env_map_car(p2);
    const auto& state = car.state;
    if (inputs & Inputs::Speed) game.speed = state.speed_kmh;
    if (inputs & Inputs::Rpm) game.rpm = state.engine_rpm;
    if (inputs & Inputs::Gear) game.gear = float(state.gear);
    const int opponent = car.slot >= 2 ? int(car.slot - 2) : -1;
    if (inputs & Inputs::Controls) {
        const auto* telemetry = opponent >= 0 ? exact_field()->opponent_telemetry(opponent)
                              : p2 ? field_->second_telemetry() : vehicle_->telemetry();
        if (telemetry && telemetry->steer_pct > -1000) {
            game.throttle = telemetry->throttle_pedal;
            game.brake = telemetry->brake_pedal;
            game.steering = -float(telemetry->steer_pct) / 100.f;
        } else if (opponent < 0) {
            const auto& input = p2 ? last_in2_ : last_in_;
            game.throttle = input.throttle;
            game.brake = input.brake;
            game.steering = input.steer;
        }
    }
    if (!(inputs & (Inputs::Car | Inputs::HasCar))) return;
    const CarVisual* visual = p2 && car2_visual_ ? car2_visual_.get() : car_visual_.get();
    if (opponent >= 0)
        visual = size_t(opponent) < opp_visuals_.size() ? opp_visuals_[size_t(opponent)].get() : nullptr;
    if (!visual) return;
    game.has_car = 1;
    if (inputs & Inputs::Car) {
        const auto& setup = opponent >= 0 ? exact_field()->opponent_setup(opponent)
                          : p2 ? field_->second_setup() : vehicle_->setup();
        game.car = visual->body_matrix(state, setup);
    }
}

// The car reflection map (GT3 renders the course around the view car into a 256x256 sphere map
// every frame, one per 2P half; we render a cube): course only, 0.8 m above that car, scenery
// within 200 m. [video] car_reflections = off falls back to the sky/scenery gradient.
bool RaceScreen::update_env_cube(bool p2) {
    render::View3D* view = (p2 ? view2_ : view_).get();
    if (!env_cube_on_ || !view || !course_scene_) return false;
    const MapCar car = env_map_car(p2);
    const sim::Vec3& p = car.state.position;
    render::Vec3 pos{p.x, p.y + 0.8f, p.z};
    env_items_.clear();
    const SunParams& e = sun_.params();
    constexpr float kDeg = 3.14159265f / 180.0f;
    // GT3 turns the dome by RotX(Env0 +0x48) RotY(+0x28), right-handed and post-multiplied: the
    // yaw first, then the pitch (presentation §I5; its painted glow then lies towards the sun).
    render::Mat4 sky_rot = render::rotate_x(e.sky_pitch * kDeg) * render::rotate_y(e.sky_yaw * kDeg);
    // GT3's map: the dark reflection-only sky dome and slot 5 scenery on black, unfogged and
    // unlit (fallback: the drawn course).
    bool gt3_scene = course_scene_->add_env_items(env_items_, pos, sky_rot);
    env_gt3_scene_ = gt3_scene;
    if (!gt3_scene) course_scene_->add_items(env_items_, pos);
    // Point-light courses: the six strongest lamps' discs over the map (GT3 draws them on the
    // sphere map before the car; we build them in its space as our lookup reads it: axis
    // towards the viewer, tilted 15 degrees up).
    if (gt3_scene && point_lights_.active() && e.has_env && app_ && app_->gpu()) {
        std::vector<ReflectionDisc> discs =
            point_lights_.reflection_discs(e, {p.x, p.y, p.z}, car_lamp_index(car.state, car.slot));
        render::Mat4 v = (p2 ? camera2_ : camera_).view();
        render::Vec3 x{v.at(0, 0), v.at(0, 1), v.at(0, 2)}, y{v.at(1, 0), v.at(1, 1), v.at(1, 2)};
        render::Vec3 z = render::cross(x, y);
        const render::Vec3 basis[3] = {x, y * 0.966f - z * 0.259f, y * 0.259f + z * 0.966f};
        ReflectionDiscMesh& mesh = p2 ? reflection_discs2_ : reflection_discs_;
        mesh.update(*app_->gpu(), discs, pos, basis);
        mesh.add_item(env_items_);
    }
    render::DrawOptions o = draw_options();
    o.env_cube = nullptr;
    o.draw_distance = 200;
    o.far_clip = 0;
    o.frustum_cull = true;
    o.fixed_width = o.fixed_height = 0;
    if (gt3_scene) {
        o.fog = false;
        o.quantize_rgb5 = true;
        for (int i = 0; i < 3; ++i) o.clear[i] = 0;
    }
    view->begin_batch();
    return view->render_env_cube(pos, env_items_, o, 128) != nullptr;
}

// The rear-view mirror's place in `frame` (GT3: rect (200, 20) 240x64 of the 640 x 448 picture).
// `half`: a 4:3 2P half (the original: 240 x 55 at (200, 16) of the 640 x 224 half, measured on the
// captures). On a screen wider than 4:3 the frame keeps its shape and stays centred. Ours: a
// custom camera's mirror where the player put it (its centre a share of the picture), at its size,
// kept inside the picture.
SDL_FRect RaceScreen::mirror_rect(const SDL_FRect& frame, bool half, const CustomCamera* custom) const {
    float fx = 200, fy = 20, fw = 240, fh = 64;
    SDL_FRect mr;
    if (half) { // as wide as on the 16:9 screen at most, like the half's HUD (Hud::draw_split)
        float k = std::min(frame.h / 180.0f, frame.w / 640.0f), ky = frame.h / 224.0f;
        mr = {frame.x + frame.w / 2 + (fx - 320) * k, frame.y + 16 * ky, fw * k, 55 * ky};
    } else if (original_res_) {
        float k = frame.w / 640.0f, ky = frame.h / 448.0f;
        mr = {frame.x + fx * k, frame.y + fy * ky, fw * k, fh * ky};
    } else {
        float k = frame.h / 360.0f * 0.75f, ky = frame.h / 448.0f;
        mr = {frame.x + frame.w / 2 + (fx - 320) * k, frame.y + fy * ky, fw * k, fh * ky};
    }
    if (custom) {
        mr.w = std::min(mr.w * custom->mirror_size, frame.w), mr.h = std::min(mr.h * custom->mirror_size, frame.h);
        mr.x = std::clamp(frame.x + custom->mirror_x * frame.w - mr.w / 2, frame.x, frame.x + frame.w - mr.w);
        mr.y = std::clamp(frame.y + custom->mirror_y * frame.h - mr.h / 2, frame.y, frame.y + frame.h - mr.h);
    }
    return mr;
}

// Rear-view mirror (onboard cameras, custom cameras with theirs on; GT3: a 1 px black outline,
// the in-car view with z flipped (looking back, mirrored), 1.3x zoom, far 120 m). `p2` / `half`:
// player 2's camera / a 4:3 2P half.
void RaceScreen::draw_mirror(App& app, Ui& ui, const SDL_FRect& frame, const render::DrawOptions& main, bool p2,
                             bool half) {
    const CameraRig& cam = p2 ? camera2_ : camera_;
    const CustomCamera* custom = cam.custom();
    const float size = custom ? custom->mirror_size : 1.0f;
    const SDL_FRect mr = mirror_rect(frame, half, custom);
    std::unique_ptr<render::View3D>& mv = p2 ? mirror_view2_ : mirror_view_;
    if (!mv) mv = std::make_unique<render::View3D>(*app.gpu());
    // From the in-car view (a custom camera's too: CameraRig::mirror_view), looking back.
    const render::Mat4 cam_view = cam.mirror_view();
    render::Vec3 eye = cam.mirror_eye();
    // Our 1.3x zoom of the view as it was before GT3's y scale (the mirror's own scales are
    // runtime values, presentation §M2), at the mirror's own aspect.
    float t = std::tan(cam.mirror_fovy() * 0.5f) / (1.3f * ReplayDirector::kYScale);
    TyreSmoke::View sv = smoke_view(cam, mr.w / mr.h, 2.0f * std::atan(t));
    sv.forward = {cam_view.at(2, 0), cam_view.at(2, 1), cam_view.at(2, 2)}; // the mirror looks back
    sv.far_m = 120;
    // (Not the own car: it would fill the view.)
    collect_items(eye, {cam_view.at(0, 0), cam_view.at(0, 1), cam_view.at(0, 2)}, p2, !p2, sv,
                  half ? ItemsView::SplitMirror : ItemsView::Mirror, p2 ? 1 : 0);
    render::DrawOptions o = main;
    o.mirrored = true;
    o.draw_distance = 120;
    o.far_clip = 0; // (its projection's own far plane: GT3's 120 m)
    // The mirror's own fog (Env0 +0xA90 RGB, +0xAA0 distance A, +0xAA4 minimum visibility b;
    // A = 0: a constant visibility b), per vertex like the main view's, b = 1 included.
    const SunParams& env = sun_.params();
    if (env.has_env && !no_course_fog_) {
        o.fog = true;
        o.fog_gt3 = true;
        o.fog_start = std::max(env.mirror_fog_a, 0.0f);
        o.fog_max = std::clamp(1.0f - env.mirror_fog_b, 0.0f, 1.0f);
        for (int i = 0; i < 3; ++i) o.fog_color[i] = std::clamp(env.mirror_fog_rgb[size_t(i)], 0.0f, 1.0f);
    }
    if (original_res_) o.fixed_width = int(std::lround(240 * size)), o.fixed_height = int(std::lround(64 * size));
    if (half) o.fixed_width = o.fixed_height = 0;
    render::Mat4 proj = render::perspective(2.0f * std::atan(t), mr.w / mr.h, 0.1f, 120.0f);
    render::Mat4 view = render::scale({1, 1, -1}) * cam_view;
    // An opaque backing: the course passes keep the target's alpha, which is transparent on a
    // VR HUD panel.
    SDL_SetRenderDrawColor(ui.renderer(), 0, 0, 0, 255);
    SDL_RenderFillRect(ui.renderer(), &mr);
    shader_game(o, p2);
    mv->draw(ui.renderer(), mr, view, proj, eye, items_, o);
    SDL_SetRenderDrawColor(ui.renderer(), 0, 0, 0, 255);
    SDL_RenderRect(ui.renderer(), &mr);
}

float RaceScreen::own_car_fade(bool blocks) {
    const Uint64 now = frame_clock::now_ns();
    const double dt = car_fade_ns_ ? std::min(double(now - car_fade_ns_) * 1e-9, 0.1) : 0.0;
    car_fade_ns_ = now;
    const float step = float(dt / kCarFade);
    car_fade_ = blocks ? std::max(0.0f, car_fade_ - step) : std::min(1.0f, car_fade_ + step);
    return car_fade_;
}

// Car shadow parameters from the course (Env0): colour, alpha, the light shadow's direction.
CarShadowParams RaceScreen::shadow_params() const {
    CarShadowParams p;
    const SunParams& e = sun_.params();
    if (!e.has_env || !e.has_shadow) return p;
    p.enabled = true;
    for (int i = 0; i < 3; ++i) p.rgb[i] = e.shadow_rgb[size_t(i)];
    p.alpha_scale = e.shadow_alpha;
    if (point_lights_.active()) { // per-lamp shadows: colour of lamp type 0, alpha set per lamp
        for (int i = 0; i < 3; ++i) p.rgb[i] = e.lamps[0].shadow_rgb[size_t(i)];
        p.alpha_scale = 1;
    }
    p.headlamp = e.headlamp_pool;
    float el = -e.shadow_elev * 3.14159265f / 180.0f, az = -e.shadow_az * 3.14159265f / 180.0f;
    p.shear = render::Vec3{std::sin(az), 0, std::cos(az)} * (e.shadow_len * std::cos(el));
    return p;
}

// A car's chassis height (mm, table 3 +0x16), which the car icon maker centres the car by; 0 when unknown.
float RaceScreen::icon_chassis_height(int car) {
    const std::string& label = car == -1 ? car_.label
                               : car == -2 ? (preset_.car2.empty() ? car_.label : preset_.car2) // (as the race built it)
                               : exact_field() && car >= 0 && car < exact_field()->opponents() ? exact_field()->opponent_label(car)
                                                                                               : std::string();
    auto it = icon_heights_.find(label);
    if (it != icon_heights_.end()) return it->second;
    float h = 0;
    if (const data::Car* c = db_.car(label))
        if (auto ch = db_.chassis(c->parts[3])) h = float(ch->height_mm);
    icon_heights_.emplace(label, h);
    return h;
}

// A car picture (GT3: the car icon maker renders the car model, race::car_icon_camera): the event
// display's gaps, the P.P. line and the results panel; on the 2P panel's blue, else on the bar.
void RaceScreen::draw_car_icon(App& app, int car, const SDL_FRect& rc, size_t slot, bool on_bar) {
    if (rc.w <= 1 || rc.h <= 1 || !app.gpu()) return;
    const CarVisual* v = car == -1 ? car_visual_.get()
                         : car == -2 ? (car2_visual_ ? car2_visual_.get() : car_visual_.get())
                         : car >= 0 && size_t(car) < opp_visuals_.size() ? opp_visuals_[size_t(car)].get()
                                                                          : nullptr;
    const sim::VehicleSetup* su = car == -1 ? &vehicle_->setup()
                                  : car == -2 && field_ ? &field_->second_setup()
                                  : car >= 0 && exact_field() && car < exact_field()->opponents() ? &exact_field()->opponent_setup(car)
                                                                                                  : nullptr;
    if (!v || !su) return;
    while (icon_views_.size() <= slot) icon_views_.push_back(std::make_unique<render::View3D>(*app.gpu()));
    sim::VehicleState st;
    st.orientation = {1, 0, 0, 0};
    for (size_t i = 0; i < 4; ++i) {
        const auto& w = su->wheels[i];
        st.wheels[i].contact = {w.rest_center.x, 0, w.rest_center.z};
        st.wheels[i].suspension = w.static_suspension;
        st.wheels[i].grounded = true;
    }
    // The icon maker's level view from the front left, the car's middle on the axis; a car without a
    // chassis record (none on the discs) by its wheel centres.
    const float height_mm = icon_chassis_height(car);
    race::CarIconCamera cam = race::car_icon_camera(height_mm > 0 ? height_mm : su->wheels[0].rest_center.y * 2000.0f);
    std::vector<render::DrawItem> items;
    const render::Vec3 eye = cam.eye;
    CarLook look;
    look.lod = 0; // (as the icon maker draws it)
    v->add_items(items, st, *su, eye, look);
    render::DrawOptions o;
    o.gt3_lighting = true;
    o.light_dir = {-0.4f, 0.8f, -0.5f};
    o.reflection_fresnel = 0.8f; // dark studio-like surroundings: no grey haze on the paint
    for (int i = 0; i < 3; ++i) o.env_sky[i] = o.env_horizon[i] = o.env_ground[i] = 0.08f;
    o.clear[0] = 0.20f, o.clear[1] = 0.20f, o.clear[2] = 0.42f, o.clear[3] = 1.0f;
    if (on_bar) o.clear[3] = 0.0f; // 1P results: the car straight on the bar (the capture)
    render::Mat4 view = render::look_at(eye, cam.target, {0, 1, 0});
    render::Mat4 proj = render::perspective(cam.fovy, cam.aspect, 0.1f, 50.0f);
    icon_views_[slot]->draw(app.renderer(), rc, view, proj, eye, items, o);
}

// The lamp index a car's lights and reflection discs are picked around (point-light courses):
// its front-left wheel's road attribute A as a signed value (-1 on the start-line strip), kept
// while the wheel finds no road (docs/formats/course.md "Point-light courses").
int RaceScreen::car_lamp_index(const sim::VehicleState& s, size_t slot) const {
    if (lamp_index_.size() <= slot) lamp_index_.resize(slot + 1, 0);
    const track::Track* rt = track_ ? track_->runtime() : nullptr;
    const sim::WheelState& w = s.wheels[0];
    RoadShade fl = rt ? road_shade(rt->road(), w.contact.x, w.contact.z, w.contact.y + 1.0f) : RoadShade{};
    if (fl.hit) lamp_index_[slot] = lamp_index(fl.raw_a);
    return lamp_index_[slot];
}

// A car's look this frame: GT3 averages the road shade (vertex attributes A, B) under the four
// wheels and scales the Env0 car light colours and the light shadow by it; the reflection is
// weakened by the car's dirt (the player's garage car; others are clean).
CarLook RaceScreen::car_look(const sim::VehicleState& s, bool player, size_t slot) const {
    CarLook look;
    look.slot = int(slot);
    const SunParams& e = sun_.params();
    const track::Track* rt = track_ ? track_->runtime() : nullptr;
    if (rt && e.has_env && point_lights_.active()) {
        render::Vec3 p{s.position.x, s.position.y, s.position.z};
        std::vector<SelectedLamp> sel = point_lights_.select(e, p, car_lamp_index(s, slot));
        render::ItemLights& il = item_lights_.emplace_back();
        for (int i = 0; i < 3; ++i) il.ambient[i] = e.global_ambient[size_t(i)];
        for (const SelectedLamp& l : sel) {
            const SunParams::LampType& t = e.lamps[size_t(l.type)];
            int k = il.count++;
            for (int i = 0; i < 3; ++i) {
                il.ambient[i] += t.ambient[size_t(i)] * l.w;
                il.dir[k][i] = (&l.dir.x)[i];
                il.diffuse[k][i] = t.diffuse[size_t(i)] * l.w;
                il.specular[k][i] = t.specular[size_t(i)] * l.w;
            }
            look.lamp_shear[k] = render::Vec3{-l.dir.x, 0, -l.dir.z} * e.shadow_len;
            look.lamp_alpha[k] = t.shadow_alpha * l.w;
        }
        look.lamp_shadows = il.count;
        if (il.count > 0) look.lights = &il;
    } else if (rt && e.has_env) {
        float a = 0, b = 0;
        int n = 0;
        for (const sim::WheelState& w : s.wheels) {
            RoadShade rs = road_shade(rt->road(), w.contact.x, w.contact.z, w.contact.y + 1.0f);
            if (!rs.hit) continue;
            a += rs.a, b += rs.b, ++n;
        }
        if (n > 0) {
            a /= float(n), b /= float(n);
            std::array<float, 3> ls = e.light_scale(a, b);
            for (int i = 0; i < 3; ++i) look.light_scale[i] = ls[size_t(i)];
            look.shadow = e.shadow_factor(a, b);
            if (player && debug_) {
                static int log_tick = 0;
                if (++log_tick % 120 == 1) LOG_INFO("road shade a %.2f b %.2f -> light %.2f %.2f %.2f F %.2f", a, b, ls[0], ls[1], ls[2], look.shadow);
            }
        } else {
            look.shadow = e.shadow_f_lit;
        }
    }
    if (player && dirt_dims_) look.reflection = 1.0f - std::clamp(float(car_dirt_), 0.0f, 0.8f);
    if (wheel_view_) {
        look.wheels = wheel_view_;
        while (wheel_tracks_.size() <= slot) wheel_tracks_.emplace_back();
        look.wheel_track = &wheel_tracks_[slot];
        look.focus = slot == own_slot(0); // the camera's car: the player's, or a replay's followed opponent
    }
    return look;
}

// The lightning's flash now (0..1): at the run's clock between its last two ticks.
float RaceScreen::weather_flash() {
    if (!weather_on() || !weather_.lightning) return 0;
    return lightning_.flash(weather_t_ + (double(frame_alpha()) - 1.0) * step_.step());
}

// The rain seen from `eye` (a view of `seat`): its camera's velocity from where it was the last frame (none across a
// cut or a jump), the streaks at the run's clock.
void RaceScreen::add_rain(const render::Vec3& eye, const render::Vec3& right, const TyreSmoke::View& v, int seat) {
    WeatherEye& we = weather_eye_[seat == 1 ? 1 : 0];
    if (we.frame != frame_serial_) {
        const render::Vec3 moved = eye - we.eye;
        const bool fresh = we.frame + 1 == frame_serial_ && frame_dt_ > 1e-4 && render::length(moved) < 5.0f;
        const render::Vec3 vel = fresh ? moved * float(1.0 / frame_dt_) : render::Vec3{};
        we.velocity = fresh ? we.velocity * 0.7f + vel * 0.3f : render::Vec3{};
        we.eye = eye, we.frame = frame_serial_;
    }
    race::Rain::View rv;
    rv.eye = eye, rv.right = right, rv.forward = v.forward, rv.velocity = we.velocity;
    rv.proj_x = v.proj_x > 0 ? v.proj_x : 1.5f;
    rv.pixels_across = view_ && view_->pixel_width() > 0 ? float(view_->pixel_width()) : 1280.0f;
    const double t = weather_t_ + (double(frame_alpha()) - 1.0) * step_.step();
    rain_.add_items(items_, rv, t, weather_.rain, weather_flash());
}

// The view a smoke pass is culled for: the camera's direction and projection x scale.
TyreSmoke::View RaceScreen::smoke_view(const CameraRig& c, float aspect, float fovy) {
    sim::Vec3 f = cam_forward(c);
    TyreSmoke::View v;
    v.forward = {f.x, f.y, f.z};
    v.proj_x = 1.0f / (std::tan(fovy * 0.5f) * std::max(aspect, 1e-3f));
    v.near_m = c.near_plane, v.far_m = c.gt3_far > 0 ? c.gt3_far : c.far_plane;
    return v;
}

// The view's own car (its slot): player 2's in the second half, else the player's or a replay's followed opponent.
size_t RaceScreen::own_slot(int seat) const {
    const bool followed_player = !(field_ && replay_focus_ >= 0);
    return seat == 1 ? 1 : followed_player ? 0 : 2 + size_t(replay_focus_);
}

// The LOD GT3 gives the car in `slot` (0 the player's, 1 player 2's, 2 + i opponent i) in a view (docs/specs/presentation.md
// §U): the last in the mirrors, the first in the licence menu's box, else by its size on screen, the view's own car (a 2P
// half's player's, a replay's followed one) at half the course's limit.
void RaceScreen::set_car_lod(CarLook& look, size_t slot, ItemsView view, int seat) const {
    look.lod_size = sun_.params().car_lod_size * (slot == own_slot(seat) ? 0.5f : 1.0f);
    look.lod = view == ItemsView::Mirror || view == ItemsView::SplitMirror ? 2 : licence_view_ ? 0 : -1;
}

// How detailed this view's cars are. Photo mode, the video export and [video] car_detail = full: every car's nearest model in
// every view, the mirrors and the wet road's reflection too. car_detail = high, the one-player race view: the game's level by
// size on screen and more while the frame rate holds (render/detail_plan.h); the views whose frames it does not judge (a split
// screen, a headset, Super Sampled PS2, scripted runs, the race behind a menu) and the mirrors keep the game's, as does
// car_detail = original.
void RaceScreen::plan_detail(const render::Vec3& eye, bool player, bool second, ItemsView view) {
    all_nearest_ = photo_ || export_ || car_detail_ == render::CarDetail::Full;
    if (view == ItemsView::Mirror || view == ItemsView::SplitMirror) return; // (the main view's plan stays)
    render::DetailBudget* budget = app_ ? app_->detail_budget() : nullptr;
    if (all_nearest_ || car_detail_ != render::CarDetail::High || view != ItemsView::Main || menu_view_ || !wheel_view_ ||
        !view_ || !budget || ss_active()) {
        detail_plan_.stop();
        return;
    }
    const RaceField* f = exact_field();
    detail_plan_.begin(*budget, {*app_->gpu(), *view_, eye, wheel_view_->view, wheel_view_->proj}, view_->stats().triangles,
                       2 + (f ? size_t(std::max(f->opponents(), 0)) : 0));
    const render::DetailView& dv = detail_plan_.view();
    const float zoom = race::lens_zoom(wheel_view_->proj);
    auto add = [&](size_t slot, const CarVisual* v, const sim::VehicleState& s) {
        const render::Vec3 at{s.position.x, s.position.y, s.position.z};
        if (!v || !dv.sees(at, 3.5f)) return;
        CarLook look;
        look.wheels = wheel_view_;
        set_car_lod(look, slot, view, 0);
        const int level = v->level(s, eye, look), copies = dv.far_copies();
        detail_plan_.car(slot, zoom / std::max(render::length(at - eye), 0.1f), slot == own_slot(0), level == 0,
                         level > 0 ? v->triangles(0, copies) : 0, level > 0 ? v->triangles(level, copies) : 0);
    };
    if (player) add(0, car_visual_.get(), render_state_);
    if (second && field_ && field_->has_second()) add(1, car2_visual_ ? car2_visual_.get() : car_visual_.get(), render_state2_);
    for (int i = 0; f && i < f->opponents() && size_t(i) < opp_visuals_.size(); ++i)
        if (i != hidden_opponent_ && !pit_hidden_[size_t(i)]) add(2 + size_t(i), opp_visuals_[size_t(i)].get(), opponent_view_state(i));
    detail_plan_.share_models();
}

// Draw items seen from `eye`: course, every car, the ghost.
void RaceScreen::collect_items(const render::Vec3& eye, const sim::Vec3& right, bool player,
                               bool second, const TyreSmoke::View& smoke_v, ItemsView view, int seat) {
    const bool mirror = view == ItemsView::Mirror || view == ItemsView::SplitMirror;
    const int focus = camera_.replay_on_partner() && onboard_partner_ >= 0 ? onboard_partner_ - 1 : replay_focus_;
    if (const RaceField* field = exact_field(); field && field->opponents() > 5)
        pit_hidden_ = exact_hidden_pit_opponents(*field, focus);
    else pit_hidden_.reset();
    using course::SceneryView;
    const SceneryView scenery = view == ItemsView::Split         ? SceneryView::Split
                                : view == ItemsView::Mirror      ? SceneryView::Mirror
                                : view == ItemsView::SplitMirror ? SceneryView::SplitMirror
                                                                 : SceneryView::Main;
    item_lights_.clear();
    if (shadows_on_) {
        auto apply = [this](CarVisual* v) {
            if (v && !v->shadow_set()) v->set_shadow(shadow_params());
        };
        apply(car_visual_.get());
        apply(car2_visual_.get());
        for (const auto& v : opp_visuals_) apply(v.get());
    }
    items_.clear();
    // The view's scenery nodes, faded in and out as its list changes (race::SceneryFade).
    const size_t f = size_t((mirror ? 2 : 0) + std::clamp(seat, 0, 1));
    race::SceneryFade& fade = scenery_fades_[f];
    fade.update(course_scene_->visible_nodes(eye, scenery), eye, fade_frames_[f] == frame_serial_ ? 0.0f : float(frame_dt_));
    fade_frames_[f] = frame_serial_;
    course_scene_->add_items(items_, eye, scenery, &fade);
    // The sun disc after the sky dome, before the backdrop and the scenery (presentation §I6): the
    // main view and the 2P halves only, in the camera's screen plane.
    const render::Vec3 cam_r{right.x, right.y, right.z};
    if (!mirror && sun_disc_.active() && render::length(smoke_v.forward) > 0)
        sun_disc_.add_items(items_, eye, cam_r, render::normalize(render::cross(cam_r, smoke_v.forward)));
    scenery_items_ = items_.size();
    // Billboards with the scenery on bit 0 of the view's course draw flags (presentation §I7): the
    // lists of the scenery nodes the view draws.
    if (sun_.params().view_flags[size_t(mirror ? ItemsView::Mirror : view)] & 1) {
        billboards_.add_items(items_, cam_r, fade.solid());
        for (const race::SceneryFade::Group& g : fade.faded())
            if (!g.nodes.empty()) billboards_.add_items(items_, cam_r, &g.nodes, g.weight, g.leaving);
    }
    if (!mirror) { // the mirror draws no pylons (presentation §H2)
        const std::array<float, 3>& l = sun_.params().scene_light0_dir;
        pylons_.add_items(items_, eye, {l[0], l[1], l[2]});
    }
    player_items_[0] = player_items_[1] = items_.size();
    plan_detail(eye, player, second, view);
    const auto nearest = [this](size_t slot) { return all_nearest_ || detail_plan_.nearest(slot); };
    // The main view with the optional passes (passes_frame_): its cars marked for them, their thrown shadows and
    // headlamp pools left to the shadow maps and lights.
    const bool passes = view == ItemsView::Main && passes_frame_.cars;
    const auto* mods = app_ && app_->gpu() ? app_->gpu()->mod_shaders() : nullptr;
    const bool tag = mods && mods->needs_surfaces() && app_->gpu()->cinema_supported();
    // Split views and mirrors share the item list builder but must not advance the main camera's body history.
    auto tag_parts = [&](size_t first) {
        if (tag && !passes)
            for (size_t k = first; k < items_.size(); ++k) items_[k].cinema_class = 3;
    };
    const auto look_of = [&](const sim::VehicleState& s, bool is_player, size_t slot) {
        CarLook look = car_look(s, is_player, slot);
        look.lamp = brake_lamps_.factor(slot); look.brake_now = brake_lamps_.now(slot);
        look.nearest = nearest(slot);
        set_car_lod(look, slot, view, seat);
        look.shadow_road = track_ ? &track_->query() : nullptr;
        look.cast_shadow = !(passes && passes_frame_.shadow_maps);
        look.headlamp_pool = !(passes && passes_frame_.full);
        return look;
    };
    if (player) {
        CarLook look = look_of(render_state_, true, 0);
        const size_t body = car_visual_->add_items(items_, render_state_, vehicle_->setup(), eye, look);
        player_items_[1] = items_.size();
        tag_parts(body);
        if (passes) mark_car(0, body, items_.size(), car_visual_->body_matrix(render_state_, vehicle_->setup()));
        detail_plan_.add_items(0, player_items_[0], player_items_[1]);
    }
    if (second && field_ && field_->has_second()) {
        const CarVisual* v2 = car2_visual_ ? car2_visual_.get() : car_visual_.get();
        CarLook look = look_of(render_state2_, false, 1);
        const size_t first = items_.size();
        const size_t body = v2->add_items(items_, render_state2_, field_->second_setup(), eye, look);
        detail_plan_.add_items(1, first, items_.size());
        tag_parts(body);
        if (passes) mark_car(1, body, items_.size(), v2->body_matrix(render_state2_, field_->second_setup()));
    }
    if (const RaceField* f = exact_field()) // (the opponents on the course: a race's, a free practice's)
        for (int i = 0; i < f->opponents() && size_t(i) < opp_visuals_.size(); ++i)
            if (opp_visuals_[size_t(i)] && i != hidden_opponent_ && !pit_hidden_[size_t(i)])
            {
                sim::VehicleState os = opponent_view_state(i);
                CarLook look = look_of(os, false, 2 + size_t(i));
                size_t first = items_.size();
                const size_t body = opp_visuals_[size_t(i)]->add_items(items_, os, f->opponent_setup(i), eye, look);
                detail_plan_.add_items(2 + size_t(i), first, items_.size());
                tag_parts(body);
                if (passes)
                    mark_car(2 + size_t(i), body, items_.size(), opp_visuals_[size_t(i)]->body_matrix(os, f->opponent_setup(i)));
                if (f->opponent_ghost(i)) // online: a ghosted remote car (no contact)
                    for (size_t k = first; k < items_.size(); ++k) items_[k].alpha = 0.5f;
            }
    detail_plan_.finish(items_);
    // The ghost (presentation §G11), live only, while Select's switch is on: a car of the race (a whole run's ghost car:
    // licence tests, time trials, machine tests; the free run's ghost car), drawn as the race draws it (not while the
    // computer drives it). The Analyzer's REPLAY: track B's lap in step with track A's.
    sim::VehicleState gs;
    const bool logger_ghost = logger_mode_ && replaying_;
    const bool live_ghost = preset_.ghost && ghost_shown_ && !replaying_ && !demo_ && !preview_;
    const sim::VehicleSetup* ghost_setup = nullptr;
    auto add_ghost = [&](const sim::VehicleSetup& su) {
        size_t first = items_.size();
        CarLook ghost_look;
        ghost_look.shadow_road = track_ ? &track_->query() : nullptr;
        ghost_look.instance = 1; // its own morph geometry (the car's is drawn this frame too)
        // Its wheels as any car's not followed by the camera (brake parts, glow, the rims' spinning image); not the
        // showroom rims' turned copies, whose MSAA samples the screen door below would cut into.
        ghost_look.wheels = wheel_view_, ghost_look.wheel_track = &ghost_wheel_track_;
        ghost_look.spin_copies = false;
        ghost_look.nearest = all_nearest_;
        set_car_lod(ghost_look, size_t(-1), view, seat); // (no view's own car)
        car_visual_->add_items(items_, gs, su, eye, ghost_look);
        const u8 half = u8(1 + (frame_serial_ & 1)); // which half of each pixel's samples: swapped each frame
        // GT3 draws the ghost car whole, with every pass the player's car has (shadow, body with its depth, glass, the
        // reflection passes, wheels), on every other row of its 640 x 448 frame (GS SCANMSK, the rows' parity swapped
        // each frame); the field it shows takes each line from two rows, so the ghost is half the picture's colour
        // there, and its own hidden faces stay hidden. Ours: half its pixels, by the ordered dither.
        constexpr float kGhostShare = 0.5f;
        // With MSAA: half of each pixel's samples instead (DrawItem::half_samples), the halves swapped each frame as GT3
        // swaps its rows; the dither is what draws without (View3D falls back to it).
        for (size_t i = first; i < items_.size(); ++i) items_[i].fade = kGhostShare, items_[i].half_samples = half;
    };
    if (live_ghost && exact_field() && (whole_run_ghost() || (lap_ghost() && track_->lap_started())) &&
        exact_ghost(*exact_field(), frame_alpha(), gs, &ghost_setup)) {
        add_ghost(*ghost_setup);
    } else if (logger_ghost && analysis_ && exact_field() && exact_ghost(*exact_field(), frame_alpha(), gs, &ghost_setup)) {
        add_ghost(*ghost_setup); // the Analyzer's race: track B's car, car 1 of the race
    } else if (logger_ghost && !logger_ghost_.empty()) {
        const double ghost_t = (double(player_.tick()) - double(logger_begin_) + frame_alpha() - 1.0) * step_.step();
        if (logger_ghost_.state_at(ghost_t, 1.0 / step_.step(), gs)) add_ghost(vehicle_->setup());
    }
    // The sparks after the cars, before the tyre smoke (presentation §L7): in the one-player view only.
    if (spark_pass_ && !mirror && sparks_.loaded())
        if (const RaceField* f = exact_field())
            if (const sim::exact::ExactRace* r = exact_race_of(*f); r && r->has_sparks()) {
                const CameraRig::Shot shot = camera_.shot();
                sparks_.add_items(items_, r->sparks(), spark_view_, frame_alpha(), spark_shot_ && !(*spark_shot_ == shot));
                spark_shot_ = shot;
            }
    // A later build's leaves, drawn in the sparks' pass (the particle manager draws both) with the sparks' view, lit by
    // the course's Env0 car light 0 as the file has it (race/leaves.h).
    if (spark_pass_ && !mirror && leaves_.loaded())
        if (const RaceField* f = exact_field())
            if (const sim::exact::ExactRace* r = exact_race_of(*f); r && r->sparks().leaves_on()) {
                LeafLight light;
                if (const SunParams& e = sun_.params(); e.has_env)
                    light.dir = e.light_dir, light.ambient = e.light_ambient, light.diffuse = e.light_diffuse;
                leaves_.add_items(items_, r->sparks(), frame_alpha(), spark_view_, light);
            }
    // A mod course's rain (race/weather.h): every view but the mirrors, after the cars, with the scene's depth.
    if (!mirror && rain_.loaded()) add_rain(eye, cam_r, smoke_v, seat);
    // (With the volumetric spray, only the puffs of wheels on ground that throws no spray: update_smoke.)
    const bool main_passes = view == ItemsView::Main && passes_frame_.on;
    if (smoke_.loaded()) {
        render::Vec3 r = render::normalize(cam_r);
        // Camera-facing about the vertical: up is world up made orthogonal to the camera's right.
        render::Vec3 up = render::normalize(render::Vec3{0, 1, 0} - r * r.y);
        const size_t first = items_.size();
        smoke_.add_items(items_, eye, r, up, smoke_v, mirror);
        if (main_passes)
            for (size_t k = first; k < items_.size(); ++k) items_[k].cinema_class = 4; // (smoke, dust and spray)
    }
}

HudRun RaceScreen::hud_run() const {
    return two_player_                 ? HudRun::Battle
           : machine_                  ? (machine_->timed() ? HudRun::MachineTime : HudRun::MachineSpeed)
           : !license_event_.empty()   ? HudRun::License
           : free_run_                 ? HudRun::FreePractice
           : field_                    ? HudRun::Race
           : solo_free_run()           ? HudRun::FreeRun
                                       : HudRun::TimeTrial;
}

// The speedometer's top speed (presentation §D1): from the rev limit, the rear wheel radius, the
// top gear and the final drive; 0 when the car has no gears.
float hud_top_speed_kmh(const CarSetup& c) {
    if (c.ratios.empty() || c.final_drive <= 0) return 0;
    return c.limit_rpm / 60.0f * 2 * 3.14159f * c.wheels.radius[1] / (c.ratios.back() * c.final_drive) * 3.6f;
}

HudData RaceScreen::hud_data(int player) {
    HudData d;
    d.imperial = imperial_;
    bool p2 = player == 1;
    const sim::VehicleState& s = p2 ? render_state2_ : render_state_;
    const sim::VehicleSetup& su = p2 ? field_->second_setup() : vehicle_->setup();
    const CameraRig& cam = p2 ? camera2_ : camera_;
    const sim::ControlInputs& in = p2 ? last_in2_ : last_in_;
    d.speed_kmh = s.speed_kmh;
    d.rpm = s.engine_rpm;
    d.rev_limit_rpm = su.rev_limit_rpm;
    d.shift_rpm = su.upshift_rpm > 0 ? su.upshift_rpm : su.rev_limit_rpm - 500;
    if (su.forward_gears == 1) d.shift_rpm = 0; // a single-speed car (an electric mod car) never shifts: none
    d.onboard = cam.incar_hud();
    if (const float top = hud_top_speed_kmh(car_); top > 0) d.top_speed_kmh = top;
    d.player_x = s.position.x, d.player_z = s.position.z;
    d.has_turbo = su.has_turbo;
    d.boost = p2 ? field_->second_boost() : vehicle_->boost();
    if (const RaceField* f = exact_field()) {
        for (int i = 0; i < f->opponents(); ++i) d.others.push_back({f->opponent_state(i).position.x, f->opponent_state(i).position.z});
        if (const sim::exact::ExactRace* er = exact_race_of(*f))
            if (const auto& m = er->section_marks()) {
                d.section = true;
                d.section_start_x = m->start_x, d.section_start_z = m->start_z;
                d.section_finish_x = m->finish_x, d.section_finish_z = m->finish_z;
            }
    }
    if (field_) {
        if (field_->has_second()) {
            const sim::VehicleState& o = p2 ? render_state_ : render_state2_;
            d.others.push_back({o.position.x, o.position.z});
        }
    }
    d.gear = s.gear;
    d.automatic = in.automatic;
    if (!p2) d.hint_gear = hint_gear_, d.hint_blink = hint_blink_;
    // Odometer cluster and lamps (player 1's car; the 2P halves show no cluster).
    if (!p2) {
        d.trip_m = odometer_m_;
        // The car's own odometer and oil counter as it drives (physics §10.3): in GT mode the
        // garage car's words the run started with; the oil lamp lights once the oil is worn.
        if (vehicle_->facts()) {
            const sim::EngineCondition c = vehicle_->engine_condition();
            d.odometer_km = 2.0 * double(c.odometer) / 1000.0;
            d.oil_lamp = sim::oil_worn(c.oil_m);
        } else {
            d.odometer_km = odometer_m_ / 1000.0;
        }
        d.handbrake_lamp = in.handbrake;
        if (const sim::VehicleTelemetry* t = vehicle_->telemetry(); t && t->tcs_status >= 0) {
            d.tcs_lamp = t->tcs_status; // the car's own lamp states (F+0x521 / +0x520)
            d.asm_lamp = t->asm_status > 0 ? 1 : 0;
            d.clutch_engaged = t->clutch_locked;
        }
    }
    d.throttle = in.throttle;
    d.brake = in.brake;
    d.steer = in.steer;
    // The steering and accel / brake monitors read the car's own steering byte (percent of full
    // lock, left positive) and pedals, as the original's, so the computer's driving shows too.
    if (!p2)
        if (const sim::VehicleTelemetry* t = vehicle_->telemetry(); t && t->steer_pct > -1000) {
            d.steer = -float(t->steer_pct) / 100.0f;
            d.throttle = t->throttle_pedal, d.brake = t->brake_pedal;
        }
    if (p2) {
        FieldLap l = field_lap2();
        d.lap = l.started ? l.laps + 1 : 0;
        d.lap_time = l.current, d.last_lap = l.last, d.best_lap = l.best, d.wrong_way = l.wrong_way;
    } else {
        d.lap = track_->lap_started() ? track_->laps_completed() + 1 : 0;
        // A time trial stopped by a course-out / hit is not finished: its lap time runs on with
        // the clock (presentation §D4).
        d.lap_time = track_->current_lap_time(field_ ? field_->race_time() : race_time_);
        // Free practice: 0 until the first line crossing (the warm-up lap; presentation §B1, the conductor's HUD lap time).
        if (free_run_ && !track_->lap_started()) d.lap_time = 0;
        d.last_lap = track_->last_lap_time();
        d.best_lap = track_->best_lap_time();
        d.wrong_way = track_->wrong_way();
        // Machine tests (presentation §D4): "Time" for the time tests, the clock from GO, then
        // the time to the goal once it is reached; the top-speed test the speed lines.
        if (machine_) {
            d.lap_time = finished_ ? machine_time_ : race_time_;
            d.best_kmh = hud_top_kmh_;
        }
        // Best in the solo runs (time trials, free runs, machine tests, licence tests): the
        // visit's best lap (time to the goal, judged time), kept across retries, dashes until
        // one; the session best (best_splits_) is that car's alone (presentation §D4).
        if (whole_run_ghost() || lap_ghost())
            d.best_lap = best_splits_.best_lap() >= 0 ? double(best_splits_.best_lap()) / 1000.0 : -1;
    }
    // The layout (presentation §D4) and what its time lines show.
    HudModeSelect sel;
    sel.run = hud_run();
    sel.event_laps = race_laps_;
    sel.time_limit_min = time_limit_ > 0 ? int(time_limit_ / 60.0) : 0;
    sel.wide = !app_ || !split_horizontal(*app_);
    sel.play = replaying_ ? HudPlay::Replay : HudPlay::Live;
    sel.battle_split_replay = replaying_ && two_player_ && replay_settings_.split;
    d.mode = hud_mode(sel);
    if (preset_.hud_mode >= 0 && !hud_layout(HudMode(preset_.hud_mode)).empty()) d.mode = HudMode(preset_.hud_mode);
    d.live = !replaying_ && !attract_;
    // A pod race's stop prompts, in the car message's place (the display's message draw, 0x1907F0: 0x10 "stop and pull
    // the handbrake" in amber, 0x11 "go back to the stop area" in red). The disc's texts; where its text file has none
    // (2001 Tokyo, whose program holds Japanese defaults), the English release's (Tokyo-Geneva's American English).
    if (const int prompt = pod_prompt(p2 ? 1 : 0); prompt == 0x10 || prompt == 0x11) {
        d.car_message = prompt == 0x10 ? race_text("RACEDISPLAY_PodSitDown", "Stop and pull your emergency brake", true)
                                       : race_text("RACEDISPLAY_PodOverrun", "Return to STOP AREA", true);
        d.car_message_red = prompt == 0x11;
    }
    const LapList& laps = lap_lists_[p2 ? 1 : 0];
    d.lap_times.assign(laps.recent.begin(), laps.recent.end());
    d.laps_recorded = laps.count;
    // Total / Time: the recorded laps and the current one, the recorded ones alone once the
    // car has finished (a time trial's FAIL is no finish).
    d.finished = p2 ? finished2_ : finished_ && !tt_failed_ && !pod_disqualified();
    d.total_time = d.finished ? laps.sum : laps.sum + std::max(0.0, d.lap_time);
    if (d.lap_time < 0 && !d.finished) d.total_time = laps.count > 0 ? laps.sum : -1;
    // Record Lap / P.P. / Fastest: the session's fastest lap driven (every car's in races, the
    // player's in solo runs; dashes until the first lap, kept across retries).
    // (Free practice: every car's allowed laps, race info + 0x8BC, which the exact core keeps.)
    d.session_best = field_ ? (session_best_ms_ >= 0 ? double(session_best_ms_) / 1000.0 : -1)
                     : free_run_ ? (exact_session_[4] != race::kPracticeNoTime ? double(exact_session_[4]) / 1000.0 : -1)
                                 : (best_splits_.best_lap() >= 0 ? double(best_splits_.best_lap()) / 1000.0 : -1);
    d.pole_icon = d.mode == HudMode::FreePractice && practice_pole_car_ != kNoPoleCar; // the P.P. car's picture
    // The lap count's total: the event's laps in races, the arcade time trial's one lap
    // (presentation §B7; the capture's "Lap 1/1"), none in free runs.
    d.lap_list_lines = lap_list_lines(sel.run == HudRun::Race ? race_laps_ : 0);
    if (sel.run == HudRun::TimeTrial && from_menu_ && launch_.request.mode == "time_trial") d.total_laps = kTimeTrialLaps;
    if (field_) {
        d.total_laps = race_laps_;
        d.cars = field_->opponents() + 1 + (field_->has_second() ? 1 : 0);
        if (p2) d.position = finished2_ ? finish_position2_ : field_->second_position();
        else d.position = finished_ ? finish_position_ : field_->player_position();
        // 3, 2, 1 over the last 3 s of the hold (GT3 holds 10 s), START for 1 s after the
        // signal (rolling start: when the computer hands the car over).
        double rt = field_->race_time(), go = rolling_ ? kRollingAutoDrive : 0.0;
        d.countdown = rt < 0 ? (rt >= -3.0 ? -rt : -1) : (rt >= go && rt < go + 1.0 ? 0 : -1);
    } else if (tt_start_.countdown > 0 && (tt_start_.type == 0 || tt_start_.type == 1)) {
        // Licence / machine test standing start: the same count over the hold.
        d.countdown = tt_hold_ > 0 ? (tt_hold_ <= 3.0 ? tt_hold_ : -1) : (race_time_ < 1.0 ? 0 : -1);
    } else if (flying_go_t_ >= 0) {
        // Flying start: START for 1 s from the signal at the line (presentation §B2).
        d.countdown = race_time_ - flying_go_t_ < 1.0 ? 0 : -1;
    }
    // Free practice: the player's place among the field by best lap (the conductor's ranking 0x1F24C0, car + 0x1465).
    if (!field_ && free_run_)
        if (const RaceField* f = exact_field(); f && f->opponents() > 0) {
            d.cars = f->opponents() + 1;
            d.position = f->player_position();
        }
    // Pit lane (the race's AI drives the car: driver kinds 2-4) / flying start run-up: AUTO DRIVE; pit-in pop-up; tyre
    // gauge when wear is on.
    const int kind = p2 ? 0 : driver_kind();
    d.auto_drive = !replaying_ && ((two_player_ && (p2 ? finished2_ : finished_)) || (kind >= 2 && kind <= 4) || flying_runup());
    // The event display: lap time, splits, gaps, "+N Laps", "Pitting in..." (presentation §D6).
    {
        const EventDisplay& ev = event_display_[p2 ? 1 : 0];
        for (const EventDisplay::Message* m : ev.visible()) d.events.push_back(*m);
        const EventDisplay::Icon icon = ev.icon();
        d.event_icon = icon.on;
        d.event_icon_dx = icon.dx, d.event_icon_dy = icon.dy;
        event_icon_car_[p2 ? 1 : 0] = icon.car;
    }
    if (!p2)
        if (const sim::VehicleTelemetry* t = vehicle_->telemetry(); t && t->wear_on) {
            d.show_tires = true;
            for (int i = 0; i < 4; ++i) d.tire_levels[size_t(i)] = t->wear_level[size_t(i)];
        }
    if (license_times_.valid() && !p2) {
        for (int i = 0; i < 3; ++i) d.license_targets[size_t(i)] = license_times_.ms[size_t(i)] / 1000.0;
        // (Best: the visit's best judged time, medal or not, above: the licence time is the only
        // "lap" a licence test posts.)
        // The licence clock (the original's HUD: clock - start): standing tests from GO,
        // flying ones from the first line crossing (0 before it); frozen at the result.
        // After the run ends the original's HUD reads the car's recorded time: the finish
        // time, or 359,999,999 after a FAIL, which its formatter shows as the font's dashes
        // (race::kHudNoTimeText).
        if (license_.state() == LicenseRun::State::Finished) d.lap_time = license_.time();
        else if (license_.state() == LicenseRun::State::Failed) d.lap_time = -1;
        else if (!license_.rules().standing && !track_->lap_started()) d.lap_time = 0;
        else d.lap_time = std::max(0.0, race_time_ - license_clock_start_);
    }
    d.car_name = car_.name;
    d.split = two_player_;
    if (app_) {
        const TouchRect sa = app_->touch().safe_area(); // touch controls: keep the HUD clear of them
        d.safe_area = {sa.x, sa.y, sa.w, sa.h};
        for (const TouchRect& c : app_->touch().control_bounds()) d.touch_controls.push_back({c.x, c.y, c.w, c.h});
    }
    // "@finish" (4 s) on a race / time-trial finish; GT3's licence pass posts no finish
    // event (presentation.md A1), so licences show none, and none on a fail.
    if ((p2 ? finished2_ : finished_) && (p2 || !tt_failed_) && license_event_.empty()) d.finish_t = finish_wait_;
    if (two_player_) d.winner_player = p2 ? (p2_won_ ? 2 : 0) : (p1_won_ ? 1 : 0);
    // The course name over the start (presentation §B3), on its own clock (not 2P: [?]). The
    // countdown, START and FINISH are written into the same message in a live run, so once one
    // shows the name is gone: a race's 10 s hold lets it play out first, a licence test's 4 s
    // hold does not. Replays and demonstrations write none of them and keep it.
    if (!replaying_ && !demo_ && (d.countdown >= 0 || d.finish_t >= 0)) title_clock_.stop();
    if (!two_player_ && title_clock_.alpha() > 0) {
        // Capitals as the original makes them (a-z only).
        for (char c : title_name_) d.intro_title += c >= 'a' && c <= 'z' ? char(c - 'a' + 'A') : c;
        d.title_alpha = title_clock_.alpha();
    }
    return d;
}

float RaceScreen::sun_visibility(const render::Vec3& eye, float fovy, const GlowCars& cars, OcclusionHistory& hist) const {
    return sun_.params().visibility(eye, fovy, [&](const render::Vec3& a, const render::Vec3& b) { return glow_blocked(cars, a, b); },
                                    &hist);
}

// `[race] split = auto|horizontal|vertical` (auto = vertical on our 16:9 screen, like GT3's
// 16:9 option); GT3R_RACE split=h|v overrides.
bool RaceScreen::split_horizontal(App& app) const {
    if (!preset_.split.empty()) return preset_.split[0] == 'h';
    std::string v = app.config().get("race", "split").value_or("auto");
    if (v == "auto") return !wide_mode_; // GT3: top / bottom in 4:3, side by side in 16:9 (wide mode)
    return v == "horizontal";
}

// Camera axes from the view matrix (rows of its rotation part).
sim::Vec3 RaceScreen::cam_right(const CameraRig& c) {
    render::Mat4 v = c.view();
    return {v.at(0, 0), v.at(0, 1), v.at(0, 2)};
}

sim::Vec3 RaceScreen::cam_forward(const CameraRig& c) {
    render::Mat4 v = c.view();
    return {-v.at(2, 0), -v.at(2, 1), -v.at(2, 2)};
}

render::DrawOptions RaceScreen::draw_options() const {
    const float* hz = course_scene_->horizon_color();
    render::DrawOptions o;
    o.frustum_cull = true;
    o.sort_blended = true;
    // GT3's far plane (Env0 +0x20; CameraRig::gt3_far) is the race view's only draw distance.
    o.far_clip = camera_.gt3_far;
    o.draw_distance = o.far_clip > 0 ? 0 : 2500;
    if (platform::is_mobile()) o.spin_copy_gap = 3.0f; // (showroom wheels: half the turned copies)
    o.fog = true;
    o.fog_start = 350;
    o.fog_end = 3000;
    o.fog_max = 0.55f;
    // GT3 clears the race view to black (clear colour 0, colour + depth; docs/formats/course.md).
    // Where no geometry is drawn (below a sky dome that stops at the horizon, ground that is
    // only a dark shadow decal, e.g. Rome's infield) the picture is black-based, not sky-coloured.
    for (int i = 0; i < 3; ++i) o.fog_color[i] = hz[i], o.clear[i] = 0.0f;
    // The course's own fog (Env0): visibility = b + (1 - b) min(1, A / z) towards the fog colour.
    // Also with b = 1 (no fog): the course packets are fogged on the GS all the same, and its fog
    // at F = 255 still takes a colour past the fog colour down a level (model.frag gs_fog).
    const SunParams& env = sun_.params();
    if (env.has_env && !no_course_fog_) {
        o.fog_gt3 = true;
        o.fog_start = std::max(env.fog_a, 0.0f);
        o.fog_max = std::clamp(1.0f - env.fog_b, 0.0f, 1.0f);
        for (int i = 0; i < 3; ++i) o.fog_color[i] = std::clamp(env.fog_rgb[size_t(i)], 0.0f, 1.0f);
    }
    apply_post_pass(o);
    o.ambient = 0.5f;
    o.light_dir = {0.3f, 0.85f, 0.35f};
    o.env_strength = 0.25f;
    // Car lighting from the course's Env0 car light (GT3 lights bodies with it and the
    // paint's material; see scene::Material).
    o.gt3_lighting = true;
    if (env.has_env && env.car_light_mask) env.day_car_lights(o); // Env0 car lights 0..3
    if (env.has_env) o.panorama[0] = env.panorama[0], o.panorama[1] = env.panorama[1];
    // Reflections: the course's sky and horizon colours around the car (stand-in for GT3's
    // per-frame sphere map), GT3's Fresnel-like weight 1 - 0.8 cos.
    const float* sky = course_scene_->sky_color();
    const float* ground = course_scene_->ground_color();
    // (From a car, scenery fills the horizon band; the sky shows only above it.)
    for (int i = 0; i < 3; ++i) o.env_sky[i] = sky[i], o.env_horizon[i] = ground[i], o.env_ground[i] = ground[i];
    o.reflection_fresnel = 0.8f;
    if (env_cube_on_ && view_) o.env_cube = view_->env_cube();
    o.env_gt3_lookup = env_gt3_scene_;
    o.reflection_strength = 1.0f;
    return o;
}

// The original's passes after its 3D picture, as View3D draws them (presentation §L6): the sun
// glare and the lamp glows go into the picture before the grade (graded, under the vignette); the
// heat haze lenses and the vignette belong to the 1P frame's replays.
void RaceScreen::add_screen_passes(render::DrawOptions& o, const SDL_FRect& rect, const CameraRig& cam,
                                   float sun_visibility, bool second, bool split, const GlowCars* glow) {
    if (!second) ++view_frame_;
    OcclusionHistory& hist = occlusion_[second ? 1 : 0]; // (begun by the caller, for the sun)
    render::ScreenBatch& ob = second ? overlay2_batch_ : overlay_batch_;
    ob.clear();
    ob.rect = rect;
    const render::Vec3 eye = cam.eye();
    sun_.add(ob, rect, cam.view(), cam.frustum(rect.w / rect.h), sun_visibility);
    if (glow) {
        auto occl = [&](const render::Vec3& a, const render::Vec3& b) { return glow_blocked(*glow, a, b); };
        // The halos in the view's depth: its depth test hides them behind the scenery and the cars.
        const render::Mat4 proj = cam.projection(rect.w / rect.h);
        // With Full lighting (the main view) the cars' lamps glow from their own shapes in the passes, and the course's
        // lamps keep their halos without their stars.
        const bool lit = !second && !split && passes_frame_.full;
        lamps_.add(ob, rect, cam.view(), eye, cam.frustum(rect.w / rect.h), occl, &proj, &hist, lit);
        if (car_lamps_.active() && !lit)
            car_lamps_.add(ob, rect, cam.view(), eye, cam.frustum(rect.w / rect.h), glow->lamps, occl, &proj, &hist);
    }
    o.overlay = &ob;
    if (weather_on()) { // (under the glare and the glows added above: drawn first)
        render::ScreenBatch w;
        w.rect = rect;
        race::add_weather_overlay(w, weather_.darkness, weather_flash());
        if (!w.empty()) {
            const u32 base = u32(w.verts.size());
            for (render::ScreenBatch::Draw& d : ob.draws) d.first += u32(w.idx.size());
            for (u32& i : ob.idx) i += base;
            w.verts.insert(w.verts.end(), ob.verts.begin(), ob.verts.end());
            w.idx.insert(w.idx.end(), ob.idx.begin(), ob.idx.end());
            w.draws.insert(w.draws.end(), ob.draws.begin(), ob.draws.end());
            ob.verts.swap(w.verts), ob.idx.swap(w.idx), ob.draws.swap(w.draws);
        }
    }
    if (second || split) return; // the 2P halves: no haze, no vignette
    const SunParams& e = sun_.params();
    // The heat haze: Env0 flag 0x20 and a course shot whose GTRC record has +0x1C set (so
    // only replays, demonstrations and the attract demo); over everything, the cars included.
    // Off unless the player turns it on ([video] heat_haze): in our sharp picture its lenses,
    // sliding across panning shots, read as jitter rather than the original's soft shimmer.
    // Photo mode (ours): on when the replay's shot it opened on had it (photo_haze_; its free view
    // is no shot of its own). Each of its renders draws the particles at its own time across the
    // shutter (photo_time_, ticks from the last one stepped: each moved by its drift that far), so
    // the photo's mean blurs the ripple as the shutter is long.
    haze_batch_.clear();
    if (heat_haze_ && haze_.active() && (cam.replay_haze() || (photo_ && photo_haze_ && cam.free_view()))) {
        const render::Mat4 proj = cam.projection(rect.w / rect.h);
        haze_.lenses(cam.view(), proj, haze_lenses_, photo_time_.value_or(0.0f));
        add_haze_lenses(haze_batch_, haze_lenses_);
        o.haze = &haze_batch_;
        if (debug_ && !haze_lenses_.empty() && haze_log_++ % 10 == 0)
            LOG_INFO("Heat haze: %zu lenses on screen, zoom m %.2f, size %.1f px (view frame %d)", haze_lenses_.size(),
                     proj.at(0, 0), haze_lenses_[0].size, view_frame_);
    }
    // The vignette: replays and demonstrations (race +0x9784) on Env0 flag 0x40 courses, unless
    // the player turns it off ([video] replay_vignette).
    vignette_batch_.clear();
    if (vignette_ && e.vignette && !live_view()) {
        add_vignette(vignette_batch_, e);
        o.vignette = &vignette_batch_;
    }
}

bool RaceScreen::overlay_view() const {
    if (two_player_ || preview_ || paused_ || editor_ || benchmark_ || logger_mode_ || !vehicle_ || !track_ ||
        attract_ || backdrop_ || !preset_.hud || (online_ && (net_.wait != NetWait::None || net_.lost || net_.left))) return false;
    return live_view() || (!online_ && (replaying_ || demo_replay()));
}

// The run's kind, targets and live marks for the overlays. (GT3's tests count no cones and it has no timed penalty.)
overlay::Session RaceScreen::overlay_session() const {
    overlay::Session s;
    switch (hud_run()) {
    case HudRun::Race:
    case HudRun::Battle: s.kind = "race"; break;
    case HudRun::License: s.kind = "license"; break;
    case HudRun::FreePractice: s.kind = "practice"; break;
    case HudRun::FreeRun:
    case HudRun::TimeTrial: s.kind = race_laps_ > 0 ? "time_trial" : "free_run"; break; // (as solo_conductor)
    case HudRun::MachineTime:
    case HudRun::MachineSpeed: s.kind = "machine_test"; break;
    }
    if (!theater_demo_.empty()) s.kind = "unknown"; // (the theater's demonstration keeps only its event's code)
    if (license_times_.valid())
        for (size_t i = 0; i < 3; ++i)
            if (license_times_.ms[i] > 0) s.targets[i] = license_times_.ms[i] / 1000.0;
    // (a machine test's marks are its own, not the course's)
    if (const size_t points = track_->split_points().size(); points && !machine_) s.sections = int(points) + 1;
    s.wrong_way = live_view() && track_->wrong_way();
    return s;
}

void RaceScreen::sample_overlay(App& app) {
    if (!app.overlays.broadcast(online_) || !overlay_view() || seeking_) return;
    if (reset_overlays_) {
        app.overlays.begin_race(app.data_dir());
        reset_overlays_ = false;
        overlay_car_.reset(), overlay_course_.reset();
    }
    const RaceField* f = exact_field();
    if (!f) return;
    overlay::Race r;
    r.online = online_;
    r.mode = replaying_ ? overlay::Mode::Replay : demo_replay() ? overlay::Mode::Watch : overlay::Mode::Drive;
    r.course = course_label_for_dirt_;
    r.laps = race_laps_;
    r.time_limit = time_limit_;
    r.can_direct = can_direct_overlay();
    if (r.can_direct) r.cameras = int(gtrc_->records.size());
    r.length = track_->length();
    r.focus = replay_focus_ >= 0 && r.mode != overlay::Mode::Drive ? replay_focus_ + 2 : 1;
    r.elapsed = field_ ? field_->race_time() : race_time_;
    r.started = r.elapsed >= 0 && !rolling_runup() && tt_hold_ <= 0 && !flying_runup();
    r.elapsed = std::max(0., r.elapsed);
    r.session = overlay_session();
    const auto* race = exact_race_of(*f);
    const auto order = f->standings();
    if (overlay_entries_.size() != size_t(f->opponents() + 1)) {
        const auto jis = app.vfs() ? disc_characters(*app.vfs()) : text::JisTable{};
        overlay_entries_.assign(size_t(f->opponents() + 1), {});
        for (int i = -1; i < f->opponents(); ++i) {
            auto& e = overlay_entries_[size_t(i + 1)];
            e.player = i == -1;
            e.id = i + 2;
            e.label = e.player ? car_.label : f->opponent_label(i);
            e.name = text::game_text_for_ui(car_display_name(e.label), &jis);
            using T = data::TableId;
            const auto parts = f->tire_parts(i);
            if (const auto t = db_.tire(T::FrontTire, parts[0])) e.front = t->compound[0];
            if (const auto t = db_.tire(T::RearTire, parts[1])) e.rear = t->compound[0];
        }
    }
    r.standings.reserve(order.size());
    for (const auto& s : order) {
        const int i = s.car;
        if (i < -1 || (online_ && i >= 0 && f->opponent_retired(i))) continue;
        const auto& v = i == -1 ? vehicle_->state() : f->opponent_state(i);
        auto& e = r.standings.emplace_back(overlay_entries_[size_t(i + 1)]);
        e.position = int(r.standings.size());
        e.speed = v.speed_kmh / 3.6;
        const auto lap = f->car_laps(i);
        e.laps = s.laps;
        e.finished = s.finished;
        if (s.finished) e.finish_time = s.time;
        e.distance = s.distance;
        if (!lap.started && e.distance > r.length * .5) e.distance -= r.length;
        if (lap.started && !s.finished) e.lap_time = lap.current;
        e.best_lap = lap.best;
        // In runs with record keeping disabled the lap list is empty. The field still
        // times every crossing (including AI and the final lap) to the millisecond.
        for (const auto& x : f->last_crossings()) {
            if (x.car != i || x.crossing.split_ms <= 0) continue;
            if (x.crossing.line) e.last_lap = double(x.crossing.split_ms) * .001;
            else if (r.session.sections) e.section = x.crossing.point + 1, e.section_lap = x.crossing.lap + 1, e.section_time = double(x.crossing.split_ms) / 1000.0;
        }
        const size_t slot = size_t(i + 1 + (i >= 0 && race && race->ghost_car() == 1));
        if (race && slot < race->flow().entries.size()) {
            const auto& laps = race->flow().entries[slot].laps.laps;
            if (e.last_lap < 0 && !laps.empty()) e.last_lap = double(laps.back()) * .001;
        }
        e.pit = e.player ? driver_kind() >= 2 && driver_kind() <= 4 : f->opponent_in_pits(i);
        e.stops = -1;
        if (race && slot < race->cars().size()) {
            const auto& c = race->cars()[slot];
            e.servicing = c.driver_kind == 3 && c.hold > 0;
            if (const auto* book = race->behavior()) {
                e.stops = race->steward(slot).stops;
                e.required_stops = book->required(int(slot));
                e.driver = book->driver(int(slot), e.stops);
                e.category = book->cars[slot].category;
                e.ballast = book->cars[slot].ballast_kg;
                e.penalty = race->penalty(slot);
            }
        }
        const auto* t = e.player ? vehicle_->telemetry() : f->opponent_telemetry(i);
        if (t && t->wear_on)
            for (size_t w = 0; w < 4; ++w) e.tires[w] = 1.f - std::clamp(float(t->wear_level[w]) / 127.f, 0.f, 1.f);
        if ((e.player ? vehicle_->car_impulse() : f->opponent_car_impulse(i)) != 0) e.contact = 2;
        else if (t && t->wall_impulse != 0) e.contact = 1;
        if (race) {
            for (const auto& hit : race->car_contacts()) {
                const int other = hit.struck == int(slot) ? hit.striker : hit.striker == int(slot) ? hit.struck : -1;
                if (other < 0 || other == race->ghost_car()) continue;
                e.contact = 2;
                e.other = other + 1 - (other > 1 && race->ghost_car() == 1);
                break;
            }
        }
        e.off_track = race && race->behavior() && slot < race->cars().size()
            ? race->steward(slot).off
            : !course_dirt_ && !e.pit && track_->is_offroad(track_->query().probe(v.position.x, v.position.z, v.position.y + 2));
        if (r.can_direct) {
            for (int n = 0; n < r.cameras; ++n) {
                const auto& shot = gtrc_->records[size_t(n)];
                if (shot.mode() != 3) e.offer_shot(n + 1, shot.start, shot.end, e.distance, gtrc_->lap_length);
            }
        }
        if (e.player && (e.finished || finished_)) r.complete = true;
    }
    app.overlays.observe(std::move(r));
}

std::span<const overlay::Command> RaceScreen::prepare_overlays(App& app, Ui& ui, HudData& d) {
    if (!app.overlays.active(overlay::Hook::Hud, online_) || !overlay_view() ||
        ((!live_view() || finished_) && !app.overlays.broadcast(online_))) return {};
    if (reset_overlays_) sample_overlay(app);
    if (reset_overlays_) {
        app.overlays.begin_race(app.data_dir());
        reset_overlays_ = false;
        overlay_car_.reset(), overlay_course_.reset();
    }
    auto vehicle = [](const sim::VehicleState& car, const sim::VehicleSetup& spec) {
        const auto forward = race::rotate(car.orientation, {0, 0, -1});
        const auto right = race::rotate(car.orientation, {1, 0, 0});
        return overlay::Vehicle{car.position.x, car.position.z, forward.x, forward.z, right.x, right.z, spec.width, spec.length};
    };
    overlay::Hud frame;
    frame.online = online_;
    frame.mode = replaying_ ? overlay::Mode::Replay : demo_replay() ? overlay::Mode::Watch : overlay::Mode::Drive;
    frame.finished = finished_;
    frame.width = ui.width(), frame.height = ui.height();
    frame.time = field_ ? field_->race_time() : race_time_;
    frame.speed = d.speed_kmh / 3.6f, frame.rpm = d.rpm, frame.redline = d.rev_limit_rpm;
    frame.gear = d.gear, frame.throttle = d.throttle, frame.brake = d.brake;
    frame.onboard = d.onboard, frame.lap = d.lap, frame.position = d.position;
    frame.lap_time = d.lap_time, frame.best_lap = d.best_lap;
    frame.progress = track_->lap_progress();
    frame.player = vehicle(render_state_, vehicle_->setup());
    frame.player.id = 1;
    if (const RaceField* f = exact_field()) {
        // The player's own car, always the one the frame's rpm and gear are read from.
        const sim::exact::ExactRace* run = app.overlays.broadcast(online_) ? exact_race_of(*f) : nullptr;
        const track::Track* track = track_->runtime();
        if (run && track && !overlay_course_) overlay_course_ = race::course_sheet(*track, run->flow_inputs(), run->course().ai);
        frame.course = overlay_course_;
        const sim::exact::ExactRace* race = replaying_ ? nullptr : run;
        if (race && !race->cars().empty()) {
            const sim::exact::Car& c = race->cars()[0];
            if (!overlay_car_)
                overlay_car_ = overlay::car_sheet(c.p.e, c.p.d, c.p.mass.host(), [&](float w) {
                    const sim::exact::F omega(w);
                    return sim::exact::power_cap(c.p.e, sim::exact::lookup_bisect(c.p.e.torque, omega), omega).host();
                });
            frame.car = overlay_car_;
            overlay::car_lamps(frame, c);
            if (overlay_car_->turbo) frame.boost = d.boost;
        }
        for (int i = 0; i < f->opponents(); ++i) {
            if (online_ && f->opponent_retired(i)) continue;
            frame.opponents.push_back(vehicle(opponent_view_state(i), f->opponent_setup(i)));
            frame.opponents.back().id = i + 2;
        }
    }
    const auto commands = app.overlays.draw(frame, &overlay_sounds_);
    if (const overlay::Cut cut = app.overlays.cut(); cut.id && can_direct_overlay()) {
        overlay_follow_ = true;
        if (field_) follow(cut.id - 1, -1, 1);
        director_.car_changed(0, true);
        director_.reset();
        if (cut.camera) director_.request_record(cut.camera - 1);
        last_shot_ = -2;
    }
    const unsigned hidden = app.overlays.hidden();
    if (hidden & overlay::Order) d.position = 0;
    if (hidden & overlay::Lap) d.hide_lap = true;
    if (hidden & overlay::Timing) d.items &= ~kItemTimes;
    if (hidden & overlay::Map) d.items &= ~kItemMap;
    if (hidden & overlay::Meters) d.items &= ~(kItemMeters | kItemAccelBrake | kItemSteering);
    return commands;
}

void RaceScreen::render_drive(App& app, Ui& ui) {
    const Uint64 now = SDL_GetPerformanceCounter();
    frame_ms_ = last_counter_ ? double(now - last_counter_) * 1000.0 / double(SDL_GetPerformanceFrequency()) : 0;
    last_counter_ = now;
    app.note_race_frame(!paused_ && !quick_ && !photo_ && !export_setup_ && !scrub_muted_ && !editor_ && !logger_mode_ &&
                        !preview_ && !backdrop_ && !demo_ && !attract_);
    // Paused, nothing in the scene moves: its last picture is shown again until something it is drawn from changes.
    // (Online the race goes on behind the menu; photo mode, the video export and a menu's backdrop draw their own. A
    // split screen and the optional passes are drawn each frame.)
    if (paused_ && app.gpu() && !online_ && !two_player_ && !passes_.any() && !quick_ && !photo_ && !export_ && !export_setup_ && !editor_)
        app.gpu()->set_scene_still();
    // A replay's seek in flight: the picture before it held (frozen at the first frame drawn while it runs) until it lands.
    const bool picture_held = scrubber_.picture_held(), picture_freeze = scrubber_.take_freeze();
    if (app.gpu()) app.gpu()->gather_uploads();
    // Once per frame; photo mode's renders upload their own times' (photo_animate), and its
    // finished photo draws nothing.
    if (!(photo_ && photo_->still())) upload_course_animations();
    // The game area (App::aspect): 640 x 360 at 16:9, 480 x 360 at 4:3 (GT3's 4:3 picture),
    // the window's shape with fill.
    const float W = ui.width(), H = ui.height();
    const auto draw_toast = [&] {
        if (toast_time_ <= 0) return;
        float w = std::ceil(Ui::text_width(toast_)) + 16;
        ui.fill(W / 2 - w / 2, 80, w, 18, Color{0, 0, 0, 170});
        ui.text(W / 2 - w / 2 + 8, 85, toast_, colors::kText);
    };
    const UiRect pic = ui.picture43();
    const SDL_FRect menu_dst{pic.x, pic.y, pic.w, pic.h};
    hud_.set_screen({0, 0, W, H});
    if (quick_) {
        ui.fill(0, 0, W, H, Color{0, 0, 0, 255});
        bool licence_box = preview_ && !license_event_.empty();
        if (panel_ == Panel::None && (backdrop_ || preview_) && (!licence_box || quick_menu_.on_root()) && app.gpu() &&
            track_ && vehicle_) {
            // The race behind the menu (race::menu_backdrop): GT3's licence menu draws it into
            // the preview box (32, 58, 280, 210) of the menu frame, the time trial's, free run's,
            // machine test's and pre-race menus over the whole frame (presentation.md); their
            // layouts are translucent there. The result menus have none (their own background).
            if (!view_) view_ = std::make_unique<render::View3D>(*app.gpu());
            float sx = menu_dst.w / 640.0f, sy = menu_dst.h / 448.0f;
            SDL_FRect box = licence_box ? SDL_FRect{menu_dst.x + 32 * sx, menu_dst.y + 58 * sy, 280 * sx, 210 * sy}
                                        : menu_dst;
            // Concept's course license menu (without the pace car): its box on the right, (332, 62, 280, 242) of the
            // Tokyo-Geneva program's 512-line frame (ShortmenuConceptLicenseRender, 0x1337F8).
            if (licence_box && concept_menus())
                box = {menu_dst.x + 332 * sx, menu_dst.y + 62.0f * 448.0f / 512.0f * sy, 280 * sx, 242.0f * 448.0f / 512.0f * sy};
            render::Vec3 eye = camera_.eye();
            const WheelView wv{camera_.view(), camera_.projection(box.w / box.h), eye, true, wheel_env_};
            wheel_view_ = &wv;
            licence_view_ = licence_box, menu_view_ = true;
            spark_pass_ = true, spark_view_ = camera_.view();
            collect_items(eye, cam_right(camera_), !camera_.hides_car() && !camera_.body_blocks_view(), true,
                          smoke_view(camera_, box.w / box.h * CameraRig::kPixelAspect, camera_.fovy()));
            spark_pass_ = false;
            licence_view_ = menu_view_ = false;
            wheel_view_ = nullptr;
            // The car's reflection map around the box's car, every frame as in the race (without it
            // the box showed none before a run, then the map of wherever the last run ended).
            update_env_cube();
            render::DrawOptions bo = draw_options();
            if (!licence_box) apply_depth_of_field(bo); // (the licence box: GT3's 2P-style pass, none)
            shader_game(bo, false);
            view_->draw(ui.renderer(), box, camera_.view(), camera_.projection(box.w / box.h), eye, items_, bo);
        }
        menu_frame_ = menu_dst;
        if (panel_ != Panel::None) draw_panel(app, menu_dst);
        else quick_menu_.draw(ui.renderer(), menu_dst);
        draw_toast();
        return;
    }
    if (!view_) view_ = std::make_unique<render::View3D>(*app.gpu()), view_->capture_from_env();
    render::DrawOptions o = draw_options();
    // (2P replays: REPLAY OPTIONS SCREEN single shows player 1's view only.)
    bool split = two_player_ && field_ && field_->has_second() && !(replaying_ && !replay_settings_.split);
    // The 2P halves have no grade (the original draws none in them; presentation §L6).
    if (split) o.post_grade.on = false;
    // 2P battle. Vertical (GT3's 16:9 option, our default on a 16:9 screen): side by side
    // (player 1 left), each 3D view letterboxed to (x0, H/6, W/2, 8H/11), the HUD on the
    // whole half. Horizontal (the PS2's 4:3 default): player 1 on top, player 2 below.
    SDL_FRect rect{0, 0, W, H};
    SDL_FRect rect2{0, 0, 0, 0}, half1{}, half2{};
    bool horizontal = split_horizontal(app);
    if (split) {
        if (horizontal) {
            half1 = rect = {0, 0, W, H / 2};
            half2 = rect2 = {0, H / 2, W, H / 2};
        } else {
            half1 = {0, 0, W / 2, H};
            half2 = {W / 2, 0, W / 2, H};
            rect = {0, H / 6, W / 2, 8 * H / 11};
            rect2 = {W / 2, H / 6, W / 2, 8 * H / 11};
        }
        ui.fill(0, 0, W, H, Color{0, 0, 0, 255});
    }
    if (original_res_ && !split) {
        // The original's frame: 640x448 internal, 4:3, pillarboxed.
        ui.fill(0, 0, W, H, Color{0, 0, 0, 255});
        rect = menu_dst;
        o.fixed_width = 640, o.fixed_height = 448;
        o.nearest = original_nearest_;
    }
    if (photo_ && !split) {
        // Photo mode's frame: the camera menu's aspect and orientation, the largest that fits, centred, black round
        // it (the original resolution's 640 x 448 cut to it in the same proportion).
        const float want = race::photo_frame_ratio(photo_aspect_, photo_orientation_);
        SDL_FRect f = rect;
        if (rect.w > rect.h * want) f.w = rect.h * want, f.x = rect.x + (rect.w - f.w) / 2;
        else f.h = rect.w / want, f.y = rect.y + (rect.h - f.h) / 2;
        if (original_res_) {
            o.fixed_width = std::max(1, int(std::lround(640.0f * f.w / rect.w)));
            o.fixed_height = std::max(1, int(std::lround(448.0f * f.h / rect.h)));
        } else {
            ui.fill(0, 0, W, H, Color{0, 0, 0, 255});
        }
        rect = f;
    }
    if (ss_active() && !split) {
        // Super Sampled PS2: its size (GT3's 640 x 448 or 960 x 720) shown 4:3, the
        // largest that fits, centred, black round it.
        const float want = 4.0f / 3.0f;
        SDL_FRect f = rect;
        if (rect.w > rect.h * want) f.w = rect.h * want, f.x = rect.x + (rect.w - f.w) / 2;
        else f.h = rect.w / want, f.y = rect.y + (rect.h - f.h) / 2;
        ui.fill(0, 0, W, H, Color{0, 0, 0, 255});
        const SsSize& sz = kSsSizes[ss_->size];
        o.fixed_width = sz.width, o.fixed_height = sz.height, o.nearest = false;
        rect = f;
    }
    if ((export_ || export_setup_) && !split) {
        // The video's frame: its aspect, the largest that fits, centred, black round it; while
        // recording, drawn at the video's own size (scaled to the screen).
        const VideoExportSettings& s = export_ ? export_->run.settings() : export_setup_->settings();
        const float want = float(s.width()) / float(s.height);
        SDL_FRect f = rect;
        if (rect.w > rect.h * want) f.w = rect.h * want, f.x = rect.x + (rect.w - f.w) / 2;
        else f.h = rect.w / want, f.y = rect.y + (rect.h - f.h) / 2;
        ui.fill(0, 0, W, H, Color{0, 0, 0, 255});
        if (export_) o.fixed_width = s.width(), o.fixed_height = s.height, o.nearest = false;
        if (export_) f = export_->run.preview_rect(rect); // (clear of the progress panel)
        rect = f;
    }
    frame_rect_ = rect;
    Uint64 t0 = SDL_GetPerformanceCounter();
#if GT3R_XR
    if (vr_stereo(app, split)) { // both eyes; the HUD and menus below go onto the panel in front
        if (update_env_cube()) o.env_cube = view_->env_cube(), o.env_gt3_lookup = env_gt3_scene_;
        view_->flush_batch();
        render_vr_eyes(app, ui, o);
        frame_rect_ = rect = {0, 0, W, H};
    } else
#endif
    {
    // The video export draws several of a tick's renders in one app frame (VideoExport::begin_frame: as many as keep the app
    // frame near VideoExport::kFrameMs), so a present held to the display's rate (a GPU without a present mode free of vsync)
    // does not hold each render to it; the screen shows the last. Photo mode and everything else: one.
    // Super Sampled PS2: the frame's renders, as many as keep it at about 30 frames a second.
    const bool ss = ss_active() && !split;
    if (export_) export_->run.begin_frame();
    const int passes = export_ ? std::numeric_limits<int>::max() : ss ? ss_begin_frame(app) : 1;
    for (int pass = 0; pass < passes; ++pass) {
    // Photo mode's accumulation: this frame's render at its own time while the shutter is open (the
    // cars from photo_car_at, the sparks and ghost by frame_alpha), its view by the photo's mode, its
    // projection nudged by its fraction of a pixel.
    // (The video export builds its frames the same way: screen_race_export.cpp.)
    PhotoRender photo;
    if (export_) {
        const std::optional<PhotoRender> next = export_render();
        if (!next && pass > 0) break; // (this app frame's renders drawn)
        photo = next.value_or(PhotoRender{});
    } else {
        photo = ss ? ss_render() : photo_render();
    }
    const bool photo_add = photo.mode == render::DrawOptions::Accumulate::Add;
    if (photo_add && export_) begin_export_render(photo.sample);
    else if (photo_add && ss) begin_ss_render(photo.sample);
    else if (photo_add) begin_photo_render(photo.sample);
    // The car's reflection map after that: built around the car where this render draws it (and
    // its lamp discs by this render's camera), so in an accumulation the reflections move with the
    // car across the shutter as the course around it does, blurring with it.
    // (The video export: the frame's Reflections setting times a frame, export_env_cube.)
    Uint64 h_e0 = SDL_GetTicksNS();
    const bool env_cube = photo_add && export_ ? export_env_cube() : photo_add && ss ? ss_env_cube() : update_env_cube();
    if (env_cube) o.env_cube = view_->env_cube(), o.env_gt3_lookup = env_gt3_scene_;
    Uint64 h_e1 = SDL_GetTicksNS();
    hitch::env_ms = double(h_e1 - h_e0) / 1e6;
    render::Vec3 eye = camera_.eye();
    // In-car view: own car not drawn; a replay's on-board car mount: the car it rides not drawn
    // (the followed car, or the partner's for mode 2's on-board cut). Ours: a custom camera whose
    // car would block its view fades it out (and back in after); fully faded, it is not drawn.
    const bool mount_in = camera_.replay_on_board();
    const float car_fade = own_car_fade(camera_.body_blocks_view());
    const bool hide_target = camera_.hides_car() || mount_in || car_fade <= 0;
    const bool followed_player = !(field_ && replay_focus_ >= 0);
    // The car the camera rides: 0 the player's, i the opponent i - 1.
    const int ridden = field_ && camera_.replay_on_partner() && onboard_partner_ >= 0 ? onboard_partner_
                       : followed_player                                                ? 0
                                                                                        : replay_focus_ + 1;
    const bool own_car = !(hide_target && ridden == 0);
    const int hidden = hide_target && ridden > 0 ? ridden - 1 : -1;
    hidden_opponent_ = hidden;
    const race::Occluder* scenery = nullptr;
    if (render::gles::remaps_depth() && !split && course_scene_ && camera_.mode() == CameraMode::Tv && camera_.focus() > 25) {
        auto nearby = [&](const sim::VehicleState& car) {
            const auto& p = car.position;
            return render::replay_vehicle_near(eye, {p.x, p.y, p.z});
        };
        bool clear = !nearby(render_state_);
        if (const RaceField* field = exact_field())
            for (int i = 0; clear && i < field->opponents(); ++i) clear = !nearby(opponent_view_state(i));
        if (clear) scenery = &course_scene_->occluder();
    }
    render::Mat4 proj = camera_.projection(rect.w / rect.h, render::gles::remaps_depth(), scenery);
    // The wheels: GT3 blurs them in the 1P frame, not in the 2P halves (docs/formats/car_model.md
    // "Wheel spin blur").
    const WheelView wv{camera_.view(), proj, eye, !split && spin_blur_on(), wheel_env_,
                       split ? rect.h / H : 1.0f};
    wheel_view_ = &wv;
    spark_pass_ = !split, spark_view_ = camera_.view(); // (the split-screen halves draw none)
    decide_passes(app, !split && !photo_add && !ss && !export_);
    collect_items(eye, cam_right(camera_), own_car, true,
                  smoke_view(camera_, rect.w / rect.h * CameraRig::kPixelAspect, camera_.fovy()), split ? ItemsView::Split : ItemsView::Main);
    if (own_car && followed_player && car_fade < 1) // (drawn translucent)
        for (size_t i = player_items_[0]; i < player_items_[1]; ++i) items_[i].alpha = std::min(items_[i].alpha, car_fade);
    spark_pass_ = false;
    wheel_view_ = nullptr;
    hidden_opponent_ = -1;
    Uint64 h_c1 = SDL_GetTicksNS();
    hitch::collect_ms = double(h_c1 - h_e1) / 1e6;
    const size_t wet_items = wet_.active() ? add_wet_road(eye, rect.w / rect.h, o) : 0;
    // This view's post-process passes (presentation §G16): the dissolve's frozen picture at
    // trunc(128 x^3) / 128, view mode 1's trail at trunc(128 a) / 128; every picture kept.
    render::DrawOptions ov = o;
    ov.keep_last = true;
    if (picture_held) { // (a replay's seek in flight: the picture before it, frozen, over every step it passes through)
        ov.snapshot = picture_freeze && pass == 0;
        ov.dissolve = 1.0f;
    } else {
        ov.snapshot = dissolve_.snapshot;
        dissolve_.snapshot = false;
        ov.dissolve = dissolve_.weight();
    }
    // (None under Super Sampled PS2: its shutter is the motion blur, and each render would take
    // the last frame's picture in again.)
    ov.trail = trail_ && !ss ? std::floor(128.0f * director_.look().trail_weight()) / 128.0f : 0.0f;
    if (!split) apply_depth_of_field(ov);
    // The passes between the scene and the grade (the glare and lamp glows inside the picture, the
    // heat haze) and the vignette (presentation §L6).
    const GlowCars glow = needs_glow_cars() ? glow_cars(own_car, true, hidden) : GlowCars{};
    occlusion_[0].begin(eye, camera_.view());
    const float sun_v = sun_visibility(eye, camera_.fovy(), glow, occlusion_[0]);
    if (debug_ && sun_.params().enabled && (++sun_log_ % 60) == 0) LOG_INFO("sun visibility %.2f", sun_v);
    add_screen_passes(ov, rect, camera_, sun_v, false, split, &glow);
    {
        const sim::VehicleState& followed = followed_player ? render_state_ : opponent_view_state(replay_focus_);
        const render::Vec3 focus{followed.position.x, followed.position.y + 0.6f, followed.position.z};
        apply_passes(ov, focus, camera_.hides_car() || mount_in, own_car, hidden);
    }
    ov.guard_near = camera_.gt3_near();
    ov.accumulate = photo.mode;
    // (Super Sampled PS2: only its last render shows the mean; the video export: only the app frame's last)
    ov.accumulate_quiet = photo_add && ((ss && !ss_->last) || (export_ && export_->render.quiet));
    if (photo_add) proj = proj * photo_shear_; // (the lens: its plane of focus kept in place)
    if (photo_add && view_->pixel_width() > 0 && view_->pixel_height() > 0) // (clip space: 2 across the picture)
        proj = render::translate({2.0f * photo.sample.dx / float(view_->pixel_width()),
                                  2.0f * photo.sample.dy / float(view_->pixel_height()), 0}) * proj;
    shader_game(ov, false);
    view_->draw(ui.renderer(), rect, camera_.view(), proj, eye, items_, ov);
    if (photo_add && export_) end_tick_render(export_->pose, export_->state);
    else if (photo_add && ss) end_tick_render(ss_->pose, ss_->state);
    else if (photo_add) end_photo_render();   // (the paused moment again)
    if (photo_save_ && photo_ && view_->accumulated() >= race::kPhotoSamples) save_photo(app); // (the mean just drawn)
    remove_wet_road(wet_items); // (the wet road's frame items belong to this view only)
    hitch::draw_ms = double(SDL_GetTicksNS() - h_c1) / 1e6;
    hitch::work.setup_ms += hitch::env_ms + hitch::collect_ms;
    hitch::work.draw_ms += hitch::draw_ms;
    hitch::meshes = view_->stats().meshes_drawn;
    if (ss && photo_add && !ss_more(hitch::env_ms + hitch::collect_ms + hitch::draw_ms)) break; // (its count drawn)
    if (export_) export_drawn(app); // (its frame's end: read back and written)
    if (!(export_ || ss) || !photo_add) break;
    } // (the passes)
    if (!replaying_ && !demo_replay() && !race_preview_ && camera_.shows_mirror() && (!split || horizontal)) // (no mirror in a replay's or demonstration's driver's view)
        draw_mirror(app, ui, rect, o, false, split);
    if (split) {
        if (!view2_) view2_ = std::make_unique<render::View3D>(*app.gpu());
        render::Vec3 eye2 = camera2_.eye();
        const WheelView wv2{camera2_.view(), camera2_.projection(rect2.w / rect2.h), eye2, false, wheel_env_, rect2.h / H};
        wheel_view_ = &wv2;
        collect_items(eye2, cam_right(camera2_), true, !camera2_.hides_car() && !camera2_.body_blocks_view(), // in-car: own car not drawn
                      smoke_view(camera2_, rect2.w / rect2.h * CameraRig::kPixelAspect, camera2_.fovy()), ItemsView::Split,
                      1);
        wheel_view_ = nullptr;
        // Player 2's own map around player 2's car (GT3's vf48 builds one per half).
        render::DrawOptions o_p2 = o;
        if (update_env_cube(true)) o_p2.env_cube = view2_->env_cube(), o_p2.env_gt3_lookup = env_gt3_scene_;
        render::DrawOptions o2 = o_p2;
        // (No glows in player 2's half; its cars still hide the sun: player 1's, and player 2's
        // own unless its camera is on board.)
        const GlowCars cars2 = sun_.params().enabled ? glow_cars(true, !camera2_.hides_car(), -1) : GlowCars{};
        occlusion_[1].begin(eye2, camera2_.view());
        add_screen_passes(o2, rect2, camera2_, sun_visibility(eye2, camera2_.fovy(), cars2, occlusion_[1]), true, true, nullptr);
        o2.guard_near = camera2_.gt3_near();
        o2.keep_last = true; // (held as the first half is while a seek runs)
        if (picture_held) o2.snapshot = picture_freeze, o2.dissolve = 1.0f;
        shader_game(o2, true);
        view2_->draw(ui.renderer(), rect2, camera2_.view(), camera2_.projection(rect2.w / rect2.h), eye2, items_, o2);
        if (horizontal && !replaying_ && camera2_.shows_mirror())
            draw_mirror(app, ui, rect2, o_p2, true, true);
    }
    } // (the flat views)
    if (preset_.gpusync) SDL_WaitForGPUIdle(app.gpu()->device()); // measure: CPU + GPU time of the 3D pass
    double draw_ms = double(SDL_GetPerformanceCounter() - t0) * 1000.0 / double(SDL_GetPerformanceFrequency());
    if (!paused_ && frame_ms_ > 0) perf_.add(frame_ms_, draw_ms);
    log_perf(false);
    // The race's first frame: the 3D view's size in pixels, and the display settings it is drawn
    // with when they changed since the last "Display:" line (a resized window, Super Sampled PS2).
    if (!view_logged_ && view_ && view_->pixel_width() > 0) {
        view_logged_ = true;
        LOG_INFO("Race: 3D view %dx%d pixels", view_->pixel_width(), view_->pixel_height());
        app.log_display();
    }

    if (logger_mode_) { // the Analyzer over the replay (or its graph over everything)
        SDL_FRect dst = original_res_ ? frame_rect_ : menu_dst;
        const float k = dst.h / 448.0f;
        if (analyzer_.view() == Analyzer::View::Graph) {
            ui.fill(0, 0, W, H, Color{0, 0, 0, 255});
        } else if (analyzer_.has_band()) { // the bottom band (bg 0..212, indicator_back 0..148) across a wide screen too
            draw_logger_display(app, ui);
            ui.fill(0, dst.y + dst.h - 212 * k, W, 64 * k, Color{51, 51, 51, 255});
            ui.fill(0, dst.y + dst.h - 148 * k, W, 148 * k, Color{0, 0, 0, 255});
        } else {
            // Gran Turismo Concept's page has no band: the race's view ends 13 + 256 lines down (0x159A98's viewport), the
            // frame below it stays clear, the logger display is drawn over it and the page's windows over that.
            ui.fill(0, dst.y + 269 * k, W, H - (dst.y + 269 * k), Color{0, 0, 0, 255});
            draw_logger_display(app, ui);
        }
        analyzer_.draw(ui.renderer(), dst);
        return;
    }
    if (photo_ || export_) {
        // Photo mode: the picture alone (render_photo's legend below).
    } else if (replaying_ && split) {
        // 2P replays: both halves, no HUD and no mark (the captures).
    } else if (((replaying_ && preset_.hud) || attract_ || demo_replay()) && !split) {
        // Replays and the attract demo (presentation §G): the mark on its timer, in replays only
        // while no ITEM is on, in the attract demo always; the REPLAY OPTIONS items and the title.
        if (attract_ || !replay_settings_.items)
            hud_.draw_replay_mark(ui.renderer(), mark_timer_.alpha(), original_res_ ? &rect : nullptr, original_res_);
        if (!attract_) draw_replay_items(app, ui, rect);
    } else if (preset_.hud) {
        HudData d = hud_data(0);
        if (split) {
            hud_.draw_split(ui.renderer(), d, half1, horizontal);
            draw_event_icons(app, 0);
            hud_.draw_split(ui.renderer(), hud_data(1), half2, horizontal);
            draw_event_icons(app, 1);
            if (horizontal) ui.fill(0, half1.h - 1, W, 2, Color{0, 0, 0, 255});
        } else {
            const auto commands = prepare_overlays(app, ui, d);
            if (original_res_) { // the HUD in the 4:3 frame
                d.four_three = true;
                hud_.draw(ui.renderer(), d, &rect);
            } else {
                hud_.draw(ui.renderer(), d);
            }
            if (d.items & kItemTimes) draw_event_icons(app, 0);
            overlay::render(ui, commands);
            if (online_) draw_online_field(ui, rect);
        }
        if (show_perf_) {
            char line[160];
            const render::DrawStats& ds = view_->stats();
            std::snprintf(line, sizeof(line), "%.1f ms  3D %dx%d  %d/%d meshes  %zuk tris  %s / %s", perf_.avg_frame,
                          view_->pixel_width(), view_->pixel_height(), ds.meshes_drawn,
                          ds.meshes_drawn + ds.meshes_culled, ds.triangles / 1000, vehicle_->backend_name(),
                          track_->backend_name());
            ui.text(10, 52, line, Color{200, 205, 215, 200});
        }
    }
    // A pod race's disqualification (the pod display's examination message, SimpleExamMessages: the disc's
    // RACEDISPLAY_Disqualification fading in and out, ConceptExamMessage): over the whole race with one player, in each
    // disqualified player's half with two (held there; the race ends once both are).
    // The game's wide mode (the text's 0.75 x scale): our screen wider than 4:3, as the HUD's 16:9 rules.
    if (!replaying_ && preset_.hud && (pod_dq_t_[0] >= 0 || pod_dq_t_[1] >= 0)) {
        const std::string dq = race_text("RACEDISPLAY_Disqualification", "FAIL", true);
        const bool wide = W > pic.w + 0.5f;
        if (!two_player_) {
            ConceptExamMessage::draw(ui.renderer(), hud_.fonts(), ConceptExamMessage::at(pod_dq_frame(0), false), dq,
                                     SDL_FRect{0, 0, W, H}, wide);
        } else if (split) {
            for (int h = 0; h < 2; ++h) {
                if (pod_dq_t_[size_t(h)] < 0) continue;
                const SDL_FRect& hf = h == 0 ? half1 : half2;
                SDL_Rect clip{int(hf.x), int(hf.y), int(hf.w), int(hf.h)};
                SDL_SetRenderClipRect(ui.renderer(), &clip);
                ConceptExamMessage::draw(ui.renderer(), hud_.fonts(), ConceptExamMessage::at(pod_dq_frame(h), true), dq,
                                         hf, wide);
                SDL_SetRenderClipRect(ui.renderer(), nullptr);
            }
        }
    }
    // Results overlay over the running race after the finish.
    if (two_player_ && split && !replaying_ && (finished_ || finished2_)) {
        // 2P (the captures): a finished player's half shows AUTO DRIVE, then the RACE RESULTS
        // panel over that half while the other player keeps racing.
        // The panel at its full-screen size, from the top of the half, clipped to it (the captures).
        std::vector<ResultRow> rows = result_rows(true);
        for (int h = 0; h < 2; ++h) {
            if (!(h == 0 ? finished_ : finished2_)) continue;
            const SDL_FRect& hf = h == 0 ? half1 : half2;
            SDL_FRect dst = menu_dst;
            dst.y = hf.y; // the full-screen panel from the top of the half
            SDL_Rect clip{int(hf.x), int(hf.y), int(hf.w), int(hf.h)};
            SDL_SetRenderClipRect(ui.renderer(), &clip);
            std::vector<SDL_FRect> icons;
            results_.draw(ui.renderer(), hud_.fonts(), rows, finish_wait_, dst, &icons);
            for (size_t i = 0; i < rows.size() && i < icons.size(); ++i) draw_car_icon(app, rows[i].car, icons[i], i);
            SDL_SetRenderClipRect(ui.renderer(), nullptr);
        }
    } else if (finished_ && !replaying_) {
        if (field_) {
            // Car pictures in every row, as in 2P (the 1P capture of the Sunday Cup results).
            // The panel covers the whole HUD, the lap / time block too (presentation §B6).
            // A championship round's POINTS and TOTAL POINT pages follow (race::ResultPanelFlow).
            std::vector<ResultRow> rows = result_panel_rows(result_panel_.page());
            std::vector<SDL_FRect> icons;
            results_.draw(ui.renderer(), hud_.fonts(), rows, result_panel_.view(finish_wait_), menu_dst, &icons);
            for (size_t i = 0; i < rows.size() && i < icons.size(); ++i) draw_car_icon(app, rows[i].car, icons[i], i, true);
        } else if (!license_event_.empty()) {
            // Over the live race (the car under the stop driver, the race camera, the HUD):
            // a 1/3 black dim, the medal model, the word and the time; or the bluish wash
            // with TIME EXPIRED / FAIL.
            int f = result_frame(), medal = presented_medal();
            SDL_FRect full{0, 0, W, H};
            if (medal >= 0) {
                license_overlay_.draw_dim(ui.renderer(), f, full);
                float w = LicenseResultOverlay::model_weight(f, medal);
                if (prize_ && w > 0) {
                    const float clear[4] = {0, 0, 0, 0};
                    prize_->set_alpha(w);
                    prize_->draw(ui.renderer(), menu_dst, clear);
                }
                license_overlay_.draw_medal(ui.renderer(), hud_.fonts(), f, medal, license_.time(), menu_dst);
            } else {
                bool failed = license_.state() == LicenseRun::State::Failed;
                license_overlay_.draw_fail(ui.renderer(), hud_.fonts(), f,
                                           race_text(failed ? "RACEDISPLAY_ExamFail" : "RACEDISPLAY_ExamTimeOver",
                                                     failed ? "FAIL" : "TIME EXPIRED", true),
                                           failed ? -1.0 : license_.time(), full);
            }
        } else if (!preset_.hud) {
            // Display off (hud=0): no time-trial FAIL / record overlays over the scene.
        } else if (tt_failed_) {
            license_overlay_.draw_fail(ui.renderer(), hud_.fonts(), result_frame(),
                                       race_text("RACEDISPLAY_TimeTrialFail", "FAIL", true), -1.0,
                                       SDL_FRect{0, 0, W, H});
        } else {
            // Time trials: the best lap; machine tests: the time to the mark or the top speed.
            TimeTrialOverlay::Data td;
            td.rank = finish_record_rank_;
            td.speed = machine_test_top_speed();
            td.value = td.speed ? double(top_speed_kmh_) : machine_ ? machine_time_ : track_->best_lap_time();
            td.imperial = imperial_;
            // (After the top-speed test's EXIT it shows 0.1 s after the press, race/post_run.h.)
            tt_overlay_.draw(ui.renderer(), hud_.fonts(), finish_wait_ + TimeTrialOverlay::kShowDelay - overlay_delay_, td,
                             menu_dst);
        }
    } else if (finished2_ && two_player_ && !replaying_) {
        results_.draw(ui.renderer(), hud_.fonts(), result_rows(), finish_wait_, menu_dst);
    }
    if (exit_transition_ > kExitHold) { // the delayed fade-out's wash, black on its last frame (presentation §C1)
        const SDL_FColor w = menu::flow::ScreenTransition::delay_fadeout_cover(exit_transition_);
        const u8 g = u8(std::lround(255.0f * w.r));
        ui.fill(0, 0, W, H, Color{g, g, g, u8(255 * w.a)});
    }
    draw_toast(); // (photo mode's too: its file is the 3D picture alone)
    if (export_) render_export(app, ui);
    else if (export_setup_) render_export_setup(ui);
    else if (photo_) render_photo(ui);
    else if (paused_) render_pause(ui);
    else {
        if (song_shown_ > 0) draw_song(ui, false);
        render_replay_scrub(ui);
    }
    if (editor_) editor_->draw(ui, editor_scene());
}

// GT3's wet-road reflection (docs/dev/RACE.md) for the main view: the buffer (slot 9, mirrored cars, lamp
// streaks) rendered and blurred, then the frame items (alpha clear, slot 13 mask, composite).
size_t RaceScreen::add_wet_road(const render::Vec3& eye, const render::Mat4& view, const render::Mat4& proj,
                                const render::Frustum& fr, const render::DrawOptions& o) {
    wet_items_.clear();
    std::vector<render::DrawItem> frame;
    if (!wet_.mask_visible(view, proj, eye)) { // no wet road in view: nothing shows of the buffer
        wet_.add_frame_items(frame, view, fr, nullptr);
        items_.insert(items_.begin() + std::ptrdiff_t(scenery_items_), frame.begin(), frame.end());
        return frame.size();
    }
    std::vector<WetRoad::Car> cars;
    CarLook mirrored;
    mirrored.nearest = all_nearest_;
    mirrored.lod = 2; // (GT3's, at any size)
    auto add = [&](const CarVisual* v, const sim::VehicleState& s, const sim::VehicleSetup& su, size_t idx) {
        if (!v) return;
        render::Mat4 mir;
        if (!CarVisual::road_mirror(s, mir)) return;
        if (wet_.params().cars) v->add_mirror_items(wet_items_, s, su, eye, mirrored);
        if (!v->lamps().empty()) cars.push_back({&v->lamps(), v->body_matrix(s, su), mir, brake_lamps_.factor(idx), brake_lamps_.now(idx)});
    };
    add(car_visual_.get(), render_state_, vehicle_->setup(), 0);
    if (field_ && field_->has_second())
        add(car2_visual_ ? car2_visual_.get() : car_visual_.get(), render_state2_, field_->second_setup(), 1);
    if (const RaceField* f = exact_field())
        for (int i = 0; i < f->opponents() && size_t(i) < opp_visuals_.size(); ++i)
            if (opp_visuals_[size_t(i)] && !pit_hidden_[size_t(i)])
                add(opp_visuals_[size_t(i)].get(), opponent_view_state(i),
                    f->opponent_setup(i), 2 + size_t(i));
    wet_.add_buffer_items(wet_items_, view, eye, cars);
    SDL_GPUTexture* t = wet_.render(*view_, view, proj, eye, wet_items_, o);
    // GT3 composites it after the scenery, before the cars and their shadows (presentation §K, §I7).
    wet_.add_frame_items(frame, view, fr, t);
    items_.insert(items_.begin() + std::ptrdiff_t(scenery_items_), frame.begin(), frame.end());
    return frame.size();
}

bool RaceScreen::night_for_passes() const {
    const SunParams& e = sun_.params();
    return race::night_course(lamps_.count(), car_lamps_.active() || point_lights_.active(), e.enabled,
                              e.light_diffuse.data(), e.light_ambient.data());
}

void RaceScreen::decide_passes(App& app, bool flat_view) {
    PassesFrame& p = passes_frame_;
    p = {};
    if (!app.gpu()) return;
    auto* mods = app.gpu()->mod_shaders();
    p.cars = mods && mods->ready() && mods->needs_surfaces() && app.gpu()->cinema_supported();
    if (!passes_.any() || !flat_view) return;
    app.gpu()->prepare_cinema(passes_.rt_mode() > 0); // (started at startup or in the settings; here when neither did)
    if (!app.gpu()->cinema_ready()) return;
    p.on = true;
    p.full = passes_.full();
    p.spray = passes_.volumetric_spray && vol_spray_.loaded();
    p.cars = p.cars || p.full || p.spray;
    p.night = night_for_passes();
    p.shadow_maps = p.full && !p.night && shadows_on_ && shadow_params().enabled;
}

void RaceScreen::mark_car(size_t slot, size_t first, size_t end, const render::Mat4& body) {
    if (prev_body_.size() <= slot) prev_body_.resize(slot + 1), prev_body_frame_.resize(slot + 1, 0);
    // (The frame before only: a car out of sight since has no motion to show.)
    const bool prev = prev_body_frame_[slot] != 0 && prev_body_frame_[slot] + 1 == frame_serial_;
    race::mark_car_items(items_, first, end, body, prev ? &prev_body_[slot] : nullptr);
    prev_body_[slot] = body, prev_body_frame_[slot] = frame_serial_;
}

void RaceScreen::apply_passes(render::DrawOptions& o, const render::Vec3& focus, bool on_board, bool own_car,
                              int hidden_opponent) {
    o.cinema = {};
    const PassesFrame& p = passes_frame_;
    if (!p.on) return;
    render::CinemaOptions& c = o.cinema;
    passes_.apply(c);
    c.tier4 = p.spray;
    c.night_course = p.night;
    if (p.full && !p.night && road_sun_.gpu()) {
        c.road_sun = road_sun_.gpu();
        c.road_sun_x = road_sun_x_;
        c.road_sun_z = road_sun_z_;
    }
    c.on_board = on_board;
    // The replays' depth of field (apply_depth_of_field) drawn by the passes' bokeh one with Full.
    c.bokeh_dof = p.full && o.dof.on;
    if (p.shadow_maps) c.shadow_dir = race::sun_from_shadow_shear(shadow_params().shear), c.has_shadow_dir = true;
    c.focus_pos = focus, c.has_focus_pos = true;
    // The frame's time (the motion blur's shutter, the auto exposure's pace): a 60 Hz frame when none passed.
    c.frame_dt = frame_dt_ > 0 ? std::clamp(float(frame_dt_), 1.0f / 240.0f, 0.1f) : 1.0f / 60.0f;
    if (p.full && c.dyn_lights) {
        cinema_lights_.clear();
        auto car = [&](const CarVisual* v, const sim::VehicleState& s, const sim::VehicleSetup& su, size_t slot, bool hidden) {
            if (!v) return;
            race::CarLights l;
            l.lamps = &v->lamps();
            l.body = v->body_matrix(s, su);
            l.forward = render::Vec3{-l.body.at(0, 2), -l.body.at(1, 2), -l.body.at(2, 2)};
            l.up = render::Vec3{l.body.at(0, 1), l.body.at(1, 1), l.body.at(2, 1)};
            float half_w = 0;
            for (const sim::VehicleSetup::Wheel& w : su.wheels) half_w = std::max(half_w, std::fabs(w.rest_center.x) + 0.5f * w.width);
            l.bounds_min = {-half_w, 0.0f, su.cog_offset.z - su.cog_front_extent};
            l.bounds_max = {half_w, 1.3f, su.cog_offset.z + su.cog_rear_extent};
            l.lamps_on = car_lamps_.active();
            l.braking = brake_lamps_.now(slot);
            l.body_hidden = hidden;
            l.ray_traced = c.rt_mode > 0;
            race::add_car_lights(cinema_lights_, l, p.night, false);
        };
        if (vehicle_) car(car_visual_.get(), render_state_, vehicle_->setup(), 0, !own_car);
        if (field_ && field_->has_second())
            car(car2_visual_ ? car2_visual_.get() : car_visual_.get(), render_state2_, field_->second_setup(), 1, false);
        if (const RaceField* f = exact_field())
            for (int i = 0; i < f->opponents() && size_t(i) < opp_visuals_.size(); ++i)
                if (!pit_hidden_[size_t(i)])
                    car(opp_visuals_[size_t(i)].get(), opponent_view_state(i), f->opponent_setup(i), 2 + size_t(i), i == hidden_opponent);
        if (!world_lamps_ready_) lamps_.collect_world_lamps(world_lamps_), world_lamps_ready_ = true;
        race::add_course_lights(cinema_lights_, world_lamps_, focus, near_lamps_);
        c.lights = &cinema_lights_;
    }
    if (p.spray) {
        vol_spray_.build_frame(focus, true, fluid_frame_);
        c.fluid = &fluid_frame_;
    }
}

// The cars a view draws, for the glow passes: their lamps (GT3 visits each car's lamps from its car
// pass, so only the drawn cars': not the camera's own car on board) and their bodies.
RaceScreen::GlowCars RaceScreen::glow_cars(bool player, bool second, int hidden_opponent) const {
    GlowCars out;
    const RaceField* f = exact_field();
    const size_t most = 2 + (f ? size_t(std::max(0, f->opponents())) : 0); // every car the view can draw: no growth below
    out.lamps.reserve(most), out.bodies.reserve(most);
    auto add = [&](const CarVisual* v, const sim::VehicleState& s, const sim::VehicleSetup& su, size_t idx) {
        if (!v) return;
        const render::Mat4 m = v->body_matrix(s, su);
        if (!v->lamps().empty())
            out.lamps.push_back({&v->lamps(), m, brake_lamps_.factor(idx), brake_lamps_.now(idx), int(idx)});
        if (race::CarOccluder o = v->occluder(s, su); !o.empty()) out.bodies.push_back(o);
    };
    if (player) add(car_visual_.get(), render_state_, vehicle_->setup(), 0);
    if (second && field_ && field_->has_second())
        add(car2_visual_ ? car2_visual_.get() : car_visual_.get(), render_state2_, field_->second_setup(), 1);
    if (f)
        for (int i = 0; i < f->opponents() && size_t(i) < opp_visuals_.size(); ++i)
            if (opp_visuals_[size_t(i)] && i != hidden_opponent && !pit_hidden_[size_t(i)])
                add(opp_visuals_[size_t(i)].get(), opponent_view_state(i),
                    f->opponent_setup(i), 2 + size_t(i));
    return out;
}

bool RaceScreen::glow_blocked(const GlowCars& cars, const render::Vec3& a, const render::Vec3& b) const {
    const size_t n = cars.bodies.size();
    if (cars.last_body < n && cars.bodies[cars.last_body].segment_blocked(a, b)) return true;
    for (size_t i = 0; i < n; ++i)
        if (i != cars.last_body && cars.bodies[i].segment_blocked(a, b)) {
            cars.last_body = i;
            return true;
        }
    return course_scene_ && course_scene_->occluder().segment_blocked(a, b, &cars.last_tri);
}

// The Analyzer's REPLAY: the logger display (racedetail mode LOGGER) over the race's cars, as the race draws it while the
// data logger plays (race info + 0x70). Gran Turismo 3 (RaceSolitaire::vf46, 0x187D30): the display twice, track A's car
// (car 0) on the whole frame and track B's (car 1, when there is one) 560 to the right; Gran Turismo Concept
// (RaceSolitaire::vf47): track A's car alone, its rows under the Analyzer's page.
void RaceScreen::draw_logger_display(App& app, Ui& ui) {
    const UiRect pic = ui.picture43();
    const SDL_FRect frame = original_res_ ? frame_rect_ : SDL_FRect{pic.x, pic.y, pic.w, pic.h};
    const bool concept_disc = app.vfs() && app.vfs()->region().game == GameKind::Concept;
    const HudData base = hud_data(0);
    for (int car = 0; car < (concept_disc ? 1 : 2); ++car) {
        HudData d = base;
        d.four_three = true;
        d.hint_gear = -1;
        race::CarDisplay c;
        const RaceField* f = exact_field();
        if (f && race::exact_car_display(*f, car, frame_alpha(), c)) {
            d.speed_kmh = c.speed_kmh, d.rpm = c.rpm, d.gear = c.gear;
            d.rev_limit_rpm = c.rev_limit_rpm, d.shift_rpm = c.shift_rpm;
            d.steer = c.steer, d.throttle = c.throttle, d.brake = c.brake;
            d.hybrid = c.hybrid, d.hybrid_level = c.hybrid_level, d.hybrid_charging = c.hybrid_charging;
        } else if (car > 0) {
            continue; // (no track B: the display's second car is none)
        }
        float(&prev)[2] = logger_pedals_[car];
        d.throttle_prev = prev[0], d.brake_prev = prev[1];
        prev[0] = d.throttle, prev[1] = d.brake;
        hud_.draw_logger(ui.renderer(), d, car == 0 ? 0.0f : 560.0f, &frame);
    }
}

} // namespace gt3r::race_screen
