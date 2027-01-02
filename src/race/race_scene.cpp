#include "race/race_scene.h"
#include "formats/model/build_cache.h"

#include "base/log.h"
#include "formats/course/course_model.h"
#include "formats/model/wheel_model.h"
#include "race/car_lamp_list.h"
#include "race/interp.h"
#include "race/replay_cameras.h"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <optional>

namespace gt3r::race {

namespace {

const char* const kWheelNames[4] = {"wheel_fl", "wheel_fr", "wheel_rl", "wheel_rr"};

void log_bounds(const char* what, const scene::Model& m) {
    LOG_INFO("Race: %s bounds (%.0f %.0f %.0f) .. (%.0f %.0f %.0f), %zu meshes", what, m.bounds_min[0], m.bounds_min[1],
             m.bounds_min[2], m.bounds_max[0], m.bounds_max[1], m.bounds_max[2], m.meshes.size());
}

// The wheel contacts' center `c`, front pair minus rear pair `fwd` and right pair minus left pair `rgt`.
void contact_frame(const sim::VehicleState& s, sim::Vec3& c, sim::Vec3& fwd, sim::Vec3& rgt) {
    c = {0, 0, 0};
    for (const sim::WheelState& w : s.wheels) c = c + w.contact * 0.25;
    fwd = (s.wheels[0].contact + s.wheels[1].contact) - (s.wheels[2].contact + s.wheels[3].contact);
    rgt = (s.wheels[1].contact + s.wheels[3].contact) - (s.wheels[0].contact + s.wheels[2].contact);
}

} // namespace

// The car model's origin (y = 0, the body's lowest point) sits at the static body height, which
// is the ride height q above the ground (GT3 places the body at ground + static CoG height, equal
// to q); the sim's car frame has its origin on the ground.
static float body_lift(const sim::VehicleSetup& setup) {
    float q = setup.wheels[0].ride_height;
    return q > 0 ? q : 0.13f; // placeholder suspension: a typical road car
}

bool car_camera_points(ByteSpan car_file, render::Vec3& p0, render::Vec3& p1) {
    auto rdf = [](ByteSpan d, size_t o) {
        u32 v = rd32(d, o);
        float f;
        std::memcpy(&f, &v, 4);
        return f;
    };
    try {
        CarFile f = CarFile::parse(car_file);
        ByteSpan g = f.info;
        if (g.size() < 0x70) return false;
        u32 n = rd32(g, 0x68), off = rd32(g, 0x6C);
        if (n < 2 || off + 0x80 > g.size()) return false;
        auto pt = [&](u32 i) { return render::Vec3{rdf(g, off + 0x40 * i), rdf(g, off + 0x40 * i + 4), rdf(g, off + 0x40 * i + 8)}; };
        p0 = pt(0), p1 = pt(1);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

render::Mat4 car_matrix(const sim::VehicleState& s) {
    const sim::Quat& q = s.orientation;
    return render::translate({s.position.x, s.position.y, s.position.z}) * render::rotate_quat(q.w, q.x, q.y, q.z);
}

float car_size(float depth, float zoom) {
    return 3.0f * 320.0f * 1.7320508f * zoom / std::max(depth, 1e-4f); // (1.7320508: the chase camera's zoom, lens_zoom 1)
}

int car_lod(float size, float limit, int lods) {
    return std::max(0, std::min(size > limit ? 0 : size > 0.33f * limit ? 1 : 2, lods - 1));
}

float lens_zoom(const render::Mat4& proj) {
    static const float chase = std::tan(0.5f * ReplayDirector::zoom_fovy(1.7320508f));
    return std::fabs(proj.at(1, 1)) * chase;
}

namespace {
// A field added to these must be compared below (a new one the size does not show: placed in padding). Primitive::recipe
// is where the primitive came from, not how it draws.
static_assert(sizeof(scene::Vertex) == 36 && sizeof(scene::Material) == 72 && sizeof(scene::Primitive) == 188,
              "scene::Primitive, Material or Vertex changed: compare the new fields in same_drawing");
// Whether two models draw the same: their meshes' geometry and passes and their textures' texels and sampling (names
// aside), so that one GPU model serves both.
bool same_drawing(const scene::Model& a, const scene::Model& b) {
    auto same = [](const auto& x, const auto& y) { return std::memcmp(&x, &y, sizeof(x)) == 0; }; // (no padding in these)
    if (a.meshes.size() != b.meshes.size() || a.textures.size() != b.textures.size()) return false;
    for (size_t i = 0; i < a.meshes.size(); ++i) {
        const scene::Mesh &m = a.meshes[i], &n = b.meshes[i];
        if (m.lod != n.lod || m.node != n.node || m.transform != n.transform || m.vertices.size() != n.vertices.size() ||
            m.indices != n.indices || m.primitives.size() != n.primitives.size())
            return false;
        if (!m.vertices.empty() && std::memcmp(m.vertices.data(), n.vertices.data(), m.vertices.size() * sizeof(scene::Vertex)) != 0)
            return false;
        for (size_t k = 0; k < m.primitives.size(); ++k) {
            const scene::Primitive &p = m.primitives[k], &q = n.primitives[k];
            const scene::Material &s = p.material, &t = q.material;
            if (p.first_index != q.first_index || p.index_count != q.index_count || p.texture != q.texture || p.flags != q.flags ||
                p.alpha_ref != q.alpha_ref || !same(s.ambient, t.ambient) || !same(s.diffuse, t.diffuse) ||
                !same(s.specular, t.specular) || !same(s.emission, t.emission) || !same(s.lamp_emission, t.lamp_emission) ||
                s.shininess != t.shininess || s.scale != t.scale || s.valid != t.valid || s.specular_local != t.specular_local ||
                p.env_rows != q.env_rows || !same(p.env_c0, q.env_c0) || !same(p.env_c1, q.env_c1) || p.env_kind != q.env_kind ||
                p.env_point != q.env_point || !same(p.env_point_pos, q.env_point_pos) || !same(p.env_alpha, q.env_alpha) ||
                p.under_ref != q.under_ref || p.under_alpha != q.under_alpha || !same(p.uv_region, q.uv_region) ||
                p.fog_own != q.fog_own || !same(p.fog_rgb, q.fog_rgb))
                return false;
        }
    }
    for (size_t i = 0; i < a.textures.size(); ++i) {
        const scene::Texture &s = a.textures[i], &t = b.textures[i];
        if (s.width != t.width || s.height != t.height || s.clamp_u != t.clamp_u || s.clamp_v != t.clamp_v ||
            s.no_mips != t.no_mips || s.nearest != t.nearest || s.coverage_ref != t.coverage_ref || s.rgba != t.rgba)
            return false;
    }
    return true;
}

// One GPU model for a car's parts that draw the same (its left wheels' are, and often all four).
class PartModels {
public:
    explicit PartModels(render::GpuContext& ctx) : ctx_(ctx) {}
    std::shared_ptr<render::GpuModel> of(scene::Model&& m) {
        for (const auto& [made, gpu] : made_)
            if (same_drawing(made, m)) return gpu;
        auto gpu = std::make_shared<render::GpuModel>(ctx_, m);
        made_.push_back({std::move(m), gpu});
        return gpu;
    }

private:
    render::GpuContext& ctx_;
    std::vector<std::pair<scene::Model, std::shared_ptr<render::GpuModel>>> made_;
};
} // namespace

CourseScene::CourseScene(render::GpuContext& ctx, ByteSpan data, const std::string& name, bool sheen)
    : frame_alpha_(sheen) {
    course::CourseModelOptions o;
    o.reflections = sheen; // road sheen (masked second pass)
    o.frame_alpha = frame_alpha_; // its mask: the frame alpha the passes leave (shadow masks included)
    o.backdrop = false;
    o.course_line = false; // its own model, below
    std::vector<gtm1::ClutSet> scenery_cluts, backdrop_cluts, env_cluts;
    std::vector<gtm1::AnimatedNodes> scenery_nodes, backdrop_nodes;
    scene::Model scenery = course::build_course_model(data, o, name, &scenery_cluts, &scenery_nodes);
    log_bounds("scenery", scenery);
    for (const scene::Mesh& m : scenery.meshes)
        for (const scene::Primitive& p : m.primitives) stats_.triangles += p.index_count / 3;
    stats_.meshes = scenery.meshes.size();
    // (The course models keep their geometry: GT3 clips at the guard band, DrawItem::guard_band.)
    scenery_ = std::make_unique<render::GpuModel>(ctx, scenery, true);
    cluts_.add(scenery_.get(), std::move(scenery_cluts));
    set_moving(scenery_moving_, ctx, scenery_.get(), std::move(scenery_nodes));
    {
        // What a car's sides reflect: the scenery's mean colour (texel x pre-lit vertex colour).
        double acc[3] = {}, n = 0;
        for (const scene::Mesh& m : scenery.meshes)
            for (const scene::Primitive& p : m.primitives) {
                if (p.texture < 0 || p.index_count == 0) continue;
                const scene::Texture& t = scenery.textures[size_t(p.texture)];
                if (t.rgba.empty()) continue;
                const scene::Vertex& v = m.vertices[m.indices[p.first_index]];
                u32 tc = t.rgba[t.rgba.size() / 2];
                const double vs = (p.flags & scene::kVertexColor2x) ? 1.0 / 128.0 : 1.0 / 255.0;
                for (int k = 0; k < 3; ++k)
                    acc[k] += double(p.index_count) * (double((tc >> (8 * k)) & 0xFF) / 255.0) *
                              (double((v.color >> (8 * k)) & 0xFF) * vs);
                n += double(p.index_count);
            }
        if (n > 0)
            for (int k = 0; k < 3; ++k) ground_[k] = float(acc[k] / n);
    }
    occluder_.add(scenery);

    // The licence course line (course.md "Course line"): the game draws it opaque after the
    // whole scenery, blended packets included. Flagged blended (its vertex alpha is 1.0, so it
    // covers like an opaque pass) so that it follows the scenery's blended passes in model order.
    scene::Model line = course::course_line_model(data, name + "/course_line");
    if (!line.meshes.empty()) {
        for (scene::Mesh& m : line.meshes)
            for (scene::Primitive& p : m.primitives) p.flags |= scene::kAlphaBlend;
        line_ = std::make_unique<render::GpuModel>(ctx, line, true);
    }

    course::CourseModelOptions bo;
    bo.scenery = bo.course_line = bo.sky = false;
    scene::Model backdrop = course::build_course_model(data, bo, name + "/backdrop", &backdrop_cluts, &backdrop_nodes);
    occluder_.add(backdrop);
    if (!backdrop.meshes.empty()) {
        log_bounds("backdrop", backdrop);
        backdrop_ = std::make_unique<render::GpuModel>(ctx, backdrop, true);
        cluts_.add(backdrop_.get(), std::move(backdrop_cluts));
        set_moving(backdrop_moving_, ctx, backdrop_.get(), std::move(backdrop_nodes));
    }

    course::CourseModelOptions so;
    so.scenery = so.course_line = so.backdrop = false;
    so.sky = true;
    scene::Model sky = course::build_course_model(data, so, name + "/sky");
    if (!sky.meshes.empty()) {
        log_bounds("sky", sky);
        // Horizon colour: average of the sky textures' lower halves (where the horizon usually is).
        auto mean_rows = [&](float out[3], bool lower) {
            double acc[3] = {}, n = 0;
            for (const scene::Texture& t : sky.textures)
                for (u32 y = lower ? t.height / 2 : 0; y < (lower ? t.height : t.height / 2); ++y)
                    for (u32 x = 0; x < t.width; ++x) {
                        u32 c = t.rgba[size_t(y) * t.width + x];
                        for (int k = 0; k < 3; ++k) acc[k] += double((c >> (8 * k)) & 0xFF) / 255.0;
                        n += 1;
                    }
            if (n > 0)
                for (int k = 0; k < 3; ++k) out[k] = float(acc[k] / n);
        };
        mean_rows(horizon_, true);
        mean_rows(sky_rgb_, false);
        sky_ = std::make_unique<render::GpuModel>(ctx, sky);
    }
    // The rear-view mirror's sky: the low-resolution dome (slot 24).
    course::CourseModelOptions mo;
    mo.scenery = mo.course_line = mo.backdrop = mo.sky = false;
    mo.sky_low = true;
    scene::Model sky_low = course::build_course_model(data, mo, name + "/sky2");
    if (!sky_low.meshes.empty()) sky_low_ = std::make_unique<render::GpuModel>(ctx, sky_low);
    // The moving nodes cover the sun and the lamps too (GT3 depth-tests the finished frame), and
    // some carry whole buildings with their flags: Smokey Mountain's hotel. They go in as they
    // stand at the start; rebuilding the tree as they move would cost more than posing them.
    for (const Moving* m : {&scenery_moving_, &backdrop_moving_})
        for (const gtm1::AnimatedNodes& a : m->nodes) occluder_.add(a.meshes());
    occluder_.build();

    // The reflection map's scene: slot 5 scenery and the slot 23 sky dome.
    course::CourseModelOptions eo;
    eo.scenery = eo.course_line = eo.backdrop = eo.sky = false;
    eo.scenery2 = true;
    scene::Model env_scenery = course::build_course_model(data, eo, name + "/env", &env_cluts);
    if (!env_scenery.meshes.empty()) {
        env_scenery_ = std::make_unique<render::GpuModel>(ctx, env_scenery);
        cluts_.add(env_scenery_.get(), std::move(env_cluts));
    }
    eo.scenery2 = false;
    eo.sky_object = true;
    scene::Model env_sky = course::build_course_model(data, eo, name + "/env_sky");
    if (!env_sky.meshes.empty()) env_sky_ = std::make_unique<render::GpuModel>(ctx, env_sky);

    // The visibility lists: GT3 draws only the nodes listed for the view point nearest the camera,
    // so parts of the scenery a hill hides are not drawn over the backdrop.
    const course::CourseFile file = course::CourseFile::parse(data);
    for (size_t v = 0; v < vis_.size(); ++v)
        if (int slot = course::scenery_list_slot(file, course::SceneryView(v)))
            vis_[v] = course::Visibility::parse(file.section(data, slot));
    env_vis_ = course::Visibility::parse(file.section(data, course::kSlotScenery2Vis));
}

void CourseScene::set_moving(Moving& m, render::GpuContext& ctx, const render::GpuModel* textures,
                             std::vector<gtm1::AnimatedNodes>&& nodes) {
    if (!textures || nodes.empty()) return;
    m.nodes = std::move(nodes), m.kept.clear();
    m.gpu = std::make_unique<render::GpuModel>(ctx, *textures);
    m.gpu->keep_geometry();
    size_t n = 0, parts = 0;
    for (const gtm1::AnimatedNodes& a : m.nodes) n += a.nodes().size(), parts += a.part_count();
    LOG_INFO("Course: %zu moving nodes, %zu parts", n, parts);
}

void CourseScene::restart_animations(float countdown) {
    cluts_.restart(countdown);
    for (Moving* m : {&scenery_moving_, &backdrop_moving_})
        for (gtm1::AnimatedNodes& a : m->nodes) a.reset();
    moving_changed_ = true;
}

void CourseScene::animate(float seconds) {
    cluts_.animate(seconds);
    for (Moving* m : {&scenery_moving_, &backdrop_moving_})
        for (gtm1::AnimatedNodes& a : m->nodes) a.update(seconds);
    moving_changed_ = moving_changed_ || seconds != 0;
}

CourseScene::AnimationState CourseScene::animation_state() const {
    AnimationState s;
    s.cluts = cluts_.state();
    for (const Moving* m : {&scenery_moving_, &backdrop_moving_})
        for (const gtm1::AnimatedNodes& a : m->nodes) s.nodes.push_back(a.state());
    return s;
}

void CourseScene::set_animation_state(const AnimationState& s) {
    cluts_.set_state(s.cluts);
    size_t i = 0;
    for (Moving* m : {&scenery_moving_, &backdrop_moving_})
        for (gtm1::AnimatedNodes& a : m->nodes)
            if (i < s.nodes.size()) a.set_state(s.nodes[i++]);
    moving_changed_ = true; // (the moving nodes' geometry built again at the next upload)
}

void CourseScene::upload_animations() {
    cluts_.upload();
    if (!moving_changed_) return;
    moving_changed_ = false;
    for (Moving* m : {&scenery_moving_, &backdrop_moving_}) {
        if (!m->gpu) continue;
        m->kept.resize(m->nodes.size());
        std::vector<render::GpuModel::MeshUpdate> meshes;
        for (size_t i = 0; i < m->nodes.size(); ++i) {
            m->nodes[i].update_meshes(m->kept[i]);
            for (const gtm1::AnimatedNodes::KeptNode& k : m->kept[i])
                if (!k.mesh.primitives.empty()) meshes.push_back({&k.mesh, k.changed});
        }
        m->gpu->update_geometry(meshes);
    }
}

bool CourseScene::add_env_items(std::vector<render::DrawItem>& items, const render::Vec3& eye,
                                const render::Mat4& sky_rotation) const {
    if (!env_scenery_ && !env_sky_) return false;
    const render::ItemLights* lights = has_lights_ ? &lights_ : nullptr;
    if (env_sky_) {
        render::DrawItem it{env_sky_.get(), render::translate(eye) * sky_rotation, 0};
        it.background = true;
        it.lights = lights;
        items.push_back(it);
    }
    if (env_scenery_) {
        render::DrawItem it{env_scenery_.get(), {}, 0};
        it.lights = lights;
        it.sphere_map = true;
        it.nodes = env_vis_.visible(eye.x, eye.y, eye.z);
        items.push_back(it);
    }
    return true;
}

void CourseScene::add_items(std::vector<render::DrawItem>& items, const render::Vec3& eye,
                            course::SceneryView view, const SceneryFade* fade) const {
    const render::ItemLights* lights = has_lights_ ? &lights_ : nullptr;
    const bool mirror = view == course::SceneryView::Mirror || view == course::SceneryView::SplitMirror;
    // The mirror draws the low-resolution sky (slot 24) and no backdrop.
    const render::GpuModel* sky = mirror && sky_low_ ? sky_low_.get() : sky_.get();
    if (sky) {
        render::DrawItem it{sky, render::translate(eye), 0};
        it.background = true;
        it.lights = lights;
        items.push_back(it);
    }
    for (const render::GpuModel* m : {backdrop_.get(), backdrop_moving_.gpu.get()}) {
        if (!m || mirror) continue;
        render::DrawItem it{m, {}, 0};
        it.draw_distance = 0; // distant scenery: never distance-culled
        it.lights = lights;
        it.sphere_map = true; // chunk kind 2: the packet's own texture as a sphere map
        it.modelview_scale = kBackdropScale; // (the sheen's viewer, the guard band's planes)
        it.guard_band = true;
        // Drawn whole before the course, then GT3 resets the depth: the scenery always covers
        // it, even where the ground lies below its sea (Tahiti Maze's lagoon shores).
        it.in_order = true;
        it.in_order_join = m == backdrop_moving_.gpu.get();
        it.depth_reset = true;
        items.push_back(it);
    }
    // The scenery and its moving nodes: `nodes` (null: all), and with `g` a group fading in or out (dithered, joined
    // to the scenery's in-order run).
    auto scenery = [&](const std::vector<u16>* nodes, const SceneryFade::Group* g) {
        for (const render::GpuModel* m : {scenery_.get(), scenery_moving_.gpu.get()}) {
            if (!m) continue;
            render::DrawItem it{m, {}, 0};
            it.nodes = nodes;   // the list's nodes in its order, as the PS2 draws them
            it.in_order = true; // (in file order without a list)
            // The moving nodes with the scenery: their opaque passes before its blended ones.
            it.in_order_join = g || m == scenery_moving_.gpu.get();
            if (g) it.fade = g->weight, it.fade_leaving = g->leaving;
            it.frame_alpha = frame_alpha_;
            it.lights = lights;
            it.sphere_map = true; // chunk kind 2: the packet's own texture as a sphere map
            it.guard_band = true;
            items.push_back(it);
        }
    };
    scenery(fade ? fade->solid() : visible_nodes(eye, view), nullptr);
    if (fade)
        for (const SceneryFade::Group& g : fade->faded())
            if (!g.nodes.empty()) scenery(&g.nodes, &g);
    if (line_) {
        render::DrawItem it{line_.get(), {}, 0};
        it.in_order = true;           // after the scenery's in-order blended passes
        it.frame_alpha = frame_alpha_; // colour only: the frame alpha stays (kKeepAlpha)
        it.draw_distance = 0;          // one mesh along the whole section: never distance-culled
        it.guard_band = true;
        items.push_back(it);
    }
}

CarVisual::CarVisual(render::GpuContext& ctx, ByteSpan car_file, const std::string& model, const WheelSpec& ws,
                     int paint, ByteSpan wheel_file, const CarBodyMod& body_mod, ByteSpan showroom_car,
                     ByteSpan showroom_wheel, std::function<std::optional<Bytes>()> stand_in_rim,
                     std::function<std::optional<Bytes>()> other_tyre, const CarBuild& build)
    : ctx_(&ctx) {
    mounts_ = car_camera_mounts(car_file);
    gtm1::BuildCache cache(build.shared); // (shared by the car's builds below; the files' bytes outlive it)
    CarModelOptions opt;
    opt.cache = &cache;
    opt.body_mod = body_mod;
    opt.generate_mod_lods = build.generate_mod_lods;
    opt.frame_alpha_reflection = build.frame_alpha_reflection;
    opt.wheel_override = wheel_file;
    opt.showroom_car = showroom_car;
    opt.showroom_wheel = showroom_wheel;
    opt.stand_in_rim = std::move(stand_in_rim);
    // A stand-in can be a different format from the requested wheel. Its bytes live in cache
    // or the input files until we read the spinning image below.
    std::array<ByteSpan, 2> rim_file; // (each axle's)
    opt.on_race_rim = [&](int lod, int axle, ByteSpan rim) {
        if (is_glb_rim(rim)) glb_rim_lods_[size_t(axle)] |= 1u << lod;
        else rim_file[size_t(axle)] = rim;
    };
    opt.other_tyre = std::move(other_tyre);
    opt.even_menu_rim_light = true; // the rims turn (issue 272)
    showroom_rims_ = CarFile::is_car(showroom_car); // (load_car_model's test for LOD 0's menu wheels)
    opt.lod = -1;
    opt.effects = true; // shadow nodes
    opt.wheel_spec = ws;
    opt.paint = paint;
    opt.morphs = &morphs_;
    std::vector<gtm1::ClutSet> cluts;
    opt.clut_sets = &cluts;
    // The brake-lamp variant, made along with the car: the node programs' brake switch (selector id 0) takes its
    // "pressed" branch (lit lens chunks with lamp materials).
    scene::Model lit;
    opt.brake_body = &lit;
    scene::Model car = load_car_model(car_file, opt, model);
    opt.on_race_rim = {};
    opt.clut_sets = nullptr; // (the other builds below: none)
    opt.brake_body = nullptr;
    for (const scene::Mesh& m : car.meshes) lods_ = std::max(lods_, m.lod + 1);
    scene::Model body = scene::extract(car, [](const scene::Mesh& m) {
        return m.name.rfind("wheel_", 0) != 0 && m.name.rfind("node", 0) != 0;
    });
    for (int k = 0; k < 3; ++k) {
        std::string n = k == 0 ? "node1" : k == 1 ? "node6" : "node5";
        shadow_src_[size_t(k)] = scene::extract(car, [&](const scene::Mesh& m) { return m.name == n; });
        for (scene::Mesh& m : shadow_src_[size_t(k)].meshes)
            for (scene::Primitive& p : m.primitives) {
                p.material = {};
                if (k < 2) {
                    p.flags = scene::kAlphaBlend | scene::kUnlit | scene::kNoDepthWrite | scene::kDoubleSided, p.texture = -1;
                } else { // headlamp pool: textured, Cs As + Cd
                    p.flags = scene::kAdditive | scene::kUnlit | scene::kNoDepthWrite | scene::kDoubleSided;
                }
            }
    }
    hood_profile_ = make_hood_camera_profile(body, ws.wheelbase);
    if (build.driver_seat) driver_seat_ = find_driver_seat(body);
    body_ = std::make_unique<render::GpuModel>(ctx, body);
    occluder_.add(body);
    occluder_.build();
    if (!morphs_.empty()) {
        scene::Model mm; // the textures the morph parts use, then their meshes at the defaults
        mm.name = model + "_morph";
        std::vector<int> map(car.textures.size(), -1);
        for (const gtm1::MorphDraws& md : morphs_)
            for (int t : md.textures())
                if (size_t(t) < map.size() && map[size_t(t)] < 0) {
                    map[size_t(t)] = int(mm.textures.size());
                    mm.textures.push_back(car.textures[size_t(t)]);
                }
        size_t draws = 0;
        for (gtm1::MorphDraws& md : morphs_) {
            md.map_textures(map);
            draws += md.size();
            for (scene::Mesh& m : md.meshes(gtm1::kCarCallbackDefaults)) mm.meshes.push_back(std::move(m));
        }
        // The CLUT animations of the textures the morph parts use.
        for (gtm1::ClutSet& c : cluts) {
            MorphClut mc;
            bool used = false;
            for (u32 r : c.textures.records()) {
                const size_t t = size_t(c.first) + r;
                if (mc.texture.size() <= r) mc.texture.resize(r + 1, -1);
                if (t < map.size() && map[t] >= 0) mc.texture[r] = map[t], used = true;
            }
            if (!used) continue;
            mc.set = std::move(c);
            morph_cluts_.push_back(std::move(mc));
        }
        morph_model_ = std::move(mm);
        LOG_INFO("Car %s: %zu morph draws (%zu LODs, ids %s), %zu animated texture sets", model.c_str(), draws, morphs_.size(),
                 [&] {
                     std::string ids;
                     for (int i : morphs_[0].ids()) ids += (ids.empty() ? "" : " ") + std::to_string(i);
                     for (int i : morphs_[0].branch_ids()) ids += (ids.empty() ? "b" : " b") + std::to_string(i);
                     return ids;
                 }().c_str(),
                 morph_cluts_.size());
    }
    try {
        lamps_ = CarLampSet::parse(CarFile::parse(car_file).info);
        if (body_mod.glb && body_mod.lamps) { // a body of its own's lamps ([lamps])
            std::vector<std::string> warnings;
            to_lamp_set(resolve_lamps(*body_mod.lamps, lamp_defs(lamps_), body_mod.glb_ground, &warnings), lamps_);
            for (const std::string& w : warnings) LOG_WARN("Car %s: %s", model.c_str(), w.c_str());
        }
        LOG_INFO("Car %s: lamps %zu head, %zu tail, %zu brake", model.c_str(), lamps_.head.size(), lamps_.tail.size(), lamps_.brake.size());
    } catch (const std::exception&) {
    }
    {
        scene::Model lit_body = scene::extract(lit, [](const scene::Mesh& m) { return m.name.rfind("node", 0) != 0; });
        if (!lit_body.meshes.empty()) body_brake_ = std::make_unique<render::GpuModel>(ctx, lit_body);
    }
    // The wheels' effects (race/wheel_fx.h): the tyre's GTTR fields, the brake records, and the
    // rim's images in the wheel file's texture table (GTM1 +0x34, table 0: entry 1 the rim,
    // entry 2 the spinning rim GT3 shows on the other cars' fast wheels).
    std::array<std::optional<scene::Texture>, 2> rim_spin; // (each axle's)
    try {
        CarFile f = CarFile::parse(car_file);
        if (f.tire.size() >= 0x1C) {
            tyre_repeats_ = rd32(f.tire, 0x10), tyre_flags_ = rd32(f.tire, 0x14);
            u32 sh = rd32(f.tire, 0x18);
            std::memcpy(&tyre_shininess_, &sh, 4);
        }
        brake_records_ = parse_brake_records(f.info);
        // Each axle's rim (the front's and the rear's are the same file unless the car gives the rear its own). A glTF
        // rim has no wheel texture table.
        for (size_t a = 0; a < 2; ++a) {
            const gtm1::Gtm1 none;
            const gtm1::Gtm1& g = rim_file[a].empty() ? none : cache.model(WheelFile::parse(rim_file[a]).gtm1);
            auto set_image = [&](size_t entry) -> std::optional<scene::Texture> {
                if (g.texset_tables.empty() || g.texset_tables[0].size() <= entry) return std::nullopt;
                const u32 k = g.texset_tables[0][entry];
                if (k >= g.texsets.size() || g.texsets[k] >= g.data.size()) return std::nullopt;
                std::vector<scene::Texture> t;
                cache.texture_set(g.data.subspan(g.texsets[k]), t, "rim_", 0, nullptr, true, nullptr, nullptr, false);
                if (t.empty()) return std::nullopt;
                return t[0];
            };
            if (a == 1 && rim_file[1].data() == rim_file[0].data() && rim_file[1].size() == rim_file[0].size()) {
                rim_width_[1] = rim_width_[0], rim_spin[1] = rim_spin[0];
                break;
            }
            if (std::optional<scene::Texture> rim = set_image(1)) rim_width_[a] = rim->width;
            rim_spin[a] = set_image(2);
        }
    } catch (const std::exception& e) {
        LOG_WARN("Car %s: wheel effects: %s", model.c_str(), e.what());
    }
    // Showroom wheels: LOD 0's race rims as well (set_brake_parts measures the menus' ones against them).
    scene::Model race_wheels;
    if (showroom_rims_) {
        CarModelOptions ro = opt;
        ro.lod = 0, ro.effects = false, ro.morphs = nullptr;
        ro.showroom_car = {}, ro.showroom_wheel = {}, ro.other_tyre = {};
        ro.body = false, ro.body_mod = {}, ro.livery.reset(), ro.resolve_paint = false; // (only the wheels are taken)
        ro.body_mod.wheel = body_mod.wheel, ro.body_mod.wheel_rear = body_mod.wheel_rear, ro.body_mod.rear_rim = body_mod.rear_rim;
        race_wheels = scene::extract(load_car_model(car_file, ro, model),
                                     [](const scene::Mesh& m) { return m.name.rfind("wheel_", 0) == 0; });
    }
    PartModels parts(ctx);
    for (int i = 0; i < 4; ++i) {
        std::string n = kWheelNames[i];
        int axle = i >> 1;
        render::Vec3 c{(i & 1 ? 0.5f : -0.5f) * ws.track[axle], ws.radius[axle], (axle ? 0.5f : -0.5f) * ws.wheelbase};
        wheel_center_[size_t(i)] = c;
        wheel_width_[size_t(axle)] = ws.width[axle];
        wheel_bound_[size_t(axle)] =
            std::sqrt(ws.radius[axle] * ws.radius[axle] + 0.25f * ws.width[axle] * ws.width[axle]);
        auto hub_model = [&](const std::string& name) {
            scene::Model w = scene::extract(car, [&](const scene::Mesh& m) { return m.name == name; });
            for (scene::Mesh& m : w.meshes)
                for (scene::Vertex& v : m.vertices) v.pos[0] -= c.x, v.pos[1] -= c.y, v.pos[2] -= c.z;
            return w;
        };
        scene::Model rim = hub_model(n);
        if (showroom_rims_) { // LOD 0's menus' rim, and the race rim it stands in for, to measure it against
            showroom_rim_[size_t(i)] = scene::extract(rim, [](const scene::Mesh& m) { return m.lod == 0; });
            race_rim_[size_t(i)] = scene::extract(race_wheels, [&](const scene::Mesh& m) { return m.name == n; });
            for (scene::Mesh& m : race_rim_[size_t(i)].meshes)
                for (scene::Vertex& v : m.vertices) v.pos[0] -= c.x, v.pos[1] -= c.y, v.pos[2] -= c.z;
            rim_discs_[size_t(i)] = rim_disc(showroom_rim_[size_t(i)]);
        }
        if (!rim.meshes.empty()) {
            if (const std::optional<scene::Texture>& spin = rim_spin[size_t(axle)]) {
                rim_spin_texture_[size_t(axle)] = int(rim.textures.size()); // (the same index in the axle's wheels' models)
                rim.textures.push_back(*spin);
            }
            rims_[size_t(i)] = parts.of(std::move(rim));
        }
        scene::Model tyre = hub_model(n + "_tyre");
        // Showroom wheels: the rim's filter mask for each face (spin_mask_shape), to LOD 0's tyre's
        // inner ring (the tyre the menus' rim sits in), kMaskOut beyond the rim's farthest vertex, so
        // the rim and the brake parts behind its spokes lie behind it and what covers the rim (the
        // body, another car) in front.
        if (const RimDisc& d = rim_discs_[size_t(i)]; showroom_rims_ && d.radius > 0) {
            constexpr float kMaskOut = 0.005f; // (metres)
            scene::Model tyre0 = scene::extract(tyre, [](const scene::Mesh& m) { return m.lod == 0; });
            const TyreRing ring = tyre_inner_ring(tyre0.meshes.empty() ? tyre : tyre0);
            for (int side = 0; side < 2; ++side)
                spin_masks_[size_t(i)][size_t(side)] =
                    std::make_unique<render::GpuModel>(ctx, spin_mask_shape(d, ring, side == 0, kMaskOut));
        }
        if (!tyre.meshes.empty()) tyres_[size_t(i)] = parts.of(std::move(tyre));
        scene::Model band = hub_model(n + "_band");
        if (!band.meshes.empty()) bands_[size_t(i)] = parts.of(std::move(band));
    }
    // The turning rims (CarBodyMod::rim_blur), for the axles whose glTF race rim has one: built as the race rims are,
    // in the same place, at the LODs the axle's rim is a glTF one at.
    const auto& blur = body_mod.rim_blur;
    if (blur[0] || blur[1]) try {
            CarModelOptions bo;
            bo.cache = &cache;
            bo.lod = -1;
            bo.body = false;
            bo.wheel_spec = ws;
            bo.frame_alpha_reflection = build.frame_alpha_reflection;
            bo.wheel_override = *(blur[0] ? blur[0] : blur[1]);
            if (blur[0] && blur[1] && blur[0] != blur[1]) {
                bo.body_mod.wheel = "front", bo.body_mod.wheel_rear = "rear";
                bo.body_mod.rear_rim = blur[1];
            }
            const scene::Model turning = load_car_model(car_file, bo, model + "_turning");
            for (int i = 0; i < 4; ++i) {
                const size_t axle = size_t(i >> 1);
                if (!blur[axle]) continue;
                const render::Vec3 c = wheel_center_[size_t(i)];
                scene::Model rim = scene::extract(turning, [&](const scene::Mesh& m) {
                    return m.name == kWheelNames[i] && m.lod >= 0 && m.lod < 32 && (glb_rim_lods_[axle] >> m.lod & 1u);
                });
                for (scene::Mesh& m : rim.meshes)
                    for (scene::Vertex& v : m.vertices) v.pos[0] -= c.x, v.pos[1] -= c.y, v.pos[2] -= c.z;
                if (!rim.meshes.empty()) turning_rims_[size_t(i)] = parts.of(std::move(rim));
            }
        } catch (const std::exception& e) {
            LOG_WARN("Car %s: turning rim: %s; the rims turn as they are", model.c_str(), e.what());
        }
}

void CarVisual::set_brake_parts(const BrakeParts& bin) {
    PartModels shared(*ctx_);
    for (int i = 0; i < 4; ++i) {
        const BrakeRecord& rec = brake_records_[size_t(i >> 1)];
        const bool right = (i & 1) != 0;
        brakes_[size_t(i)].reset(), glows_[size_t(i)].reset();
        scene::Model parts = build_brake_parts(bin, rec, right, tyre_shininess_);
        if (!parts.meshes.empty()) brakes_[size_t(i)] = shared.of(std::move(parts));
        scene::Model glow = build_brake_glow(bin, rec, right);
        if (!glow.meshes.empty()) glows_[size_t(i)] = shared.of(std::move(glow));
        // Showroom wheels: the menus' rim is deeper than the race rim GTCI places the parts for.
        showroom_brakes_[size_t(i)].reset(), showroom_glows_[size_t(i)].reset();
        const scene::Model& menu_rim = showroom_rim_[size_t(i)];
        if (menu_rim.meshes.empty()) continue;
        const BrakeRecord in = brake_record_behind_rim(bin, rec, menu_rim, race_rim_[size_t(i)], right,
                                                       0.5f * wheel_width_[size_t(i >> 1)] - 0.01f);
        if (in.offset == rec.offset) continue;
        scene::Model sp = build_brake_parts(bin, in, right, tyre_shininess_);
        if (!sp.meshes.empty()) showroom_brakes_[size_t(i)] = shared.of(std::move(sp));
        scene::Model sg = build_brake_glow(bin, in, right);
        if (!sg.meshes.empty()) showroom_glows_[size_t(i)] = shared.of(std::move(sg));
    }
}

gtm1::CarCallback car_callback_values(const sim::VehicleState& s, const sim::VehicleSetup& setup) {
    gtm1::CarCallback v = gtm1::kCarCallbackDefaults;
    for (size_t i = 0; i < 4; ++i) v.phase[i + 1] = 0.5f + 0.5f * s.wheels[i].flap;
    v.phase[5] = setup.steer_lock > 0 ? 0.5f + 0.5f * s.steer / setup.steer_lock : 0.5f;
    const sim::VehicleState::Special& k = s.special;
    v.phase[6] = k.wing;
    // (the callback's id 7, 0x220C98: the nod while the lean is level)
    v.branch[7] = k.lean == 0.5f ? 1 : 0;
    v.phase[7] = k.lean == 0.5f ? k.nod : k.lean;
    v.branch[8] = k.lamp, v.phase[8] = k.lamp_weight;
    v.branch[9] = v.branch[10] = k.mood;
    return v;
}

CarVisual::Morph& CarVisual::morph_of(int slot, int instance) const {
    Morph& mo = morph_[{slot, instance}];
    if (!mo.gpu) {
        mo.gpu = std::make_unique<render::GpuModel>(*ctx_, morph_model_);
        mo.cluts = morph_cluts_;
    }
    return mo;
}

void CarVisual::step_look(int slot, const sim::VehicleState& s, float seconds) const {
    if (morph_cluts_.empty()) return;
    Morph& mo = morph_of(slot, 0);
    const int group = car_callback_values(s, sim::VehicleSetup{}).branch[10];
    for (MorphClut& c : mo.cluts) {
        if (group != mo.group) c.set.textures.player().reset(group);
        c.set.textures.player().update(seconds, group);
    }
    mo.group = group;
}

render::Mat4 CarVisual::body_matrix(const sim::VehicleState& s, const sim::VehicleSetup& setup) const {
    return car_matrix(s) * render::translate({0, body_lift(setup), 0});
}

void CarVisual::set_shadow(const CarShadowParams& p) {
    shadow_params_ = p;
    shadow_set_ = true;
    for (int k = 0; k < 3; ++k) {
        shadow_[size_t(k)].reset();
        if (!p.enabled || shadow_src_[size_t(k)].meshes.empty()) continue;
        const bool pool = k == 2; // headlamp pool: vertex colour kept, alpha x Env0 +0x58
        if (pool && p.headlamp <= 0) continue;
        scene::Model m = shadow_src_[size_t(k)];
        // (Node 1's road-shade factor F is applied per frame: CarLook::shadow.)
        const float f = pool ? p.headlamp : p.alpha_scale;
        const u32 rgb = u32(std::clamp(p.rgb[0], 0.0f, 1.0f) * 255) | u32(std::clamp(p.rgb[1], 0.0f, 1.0f) * 255) << 8 |
                        u32(std::clamp(p.rgb[2], 0.0f, 1.0f) * 255) << 16;
        for (scene::Mesh& mesh : m.meshes)
            for (scene::Vertex& v : mesh.vertices) {
                float a = std::min(1.0f, float(v.color >> 24) / 255.0f * f);
                v.color = (pool ? v.color & 0x00FFFFFFu : rgb) | u32(a * 255 + 0.5f) << 24;
            }
        shadow_[size_t(k)] = std::make_unique<render::GpuModel>(*ctx_, m);
    }
}

int CarVisual::level(const sim::VehicleState& s, const render::Vec3& eye, const CarLook& look) const {
    if (look.lod >= 0) return std::max(0, std::min(look.lod, lods_ - 1));
    const render::Vec3 at{s.position.x, s.position.y, s.position.z};
    const WheelView* v = look.wheels;
    const float size = v ? car_size(-v->view.transform_point(at).z, lens_zoom(v->proj) * v->height)
                         : car_size(render::length(at - eye), 1);
    return car_lod(size, look.lod_size, lods_);
}

size_t CarVisual::triangles(int lod, int copies) const {
    size_t n = 0;
    const auto add = [&](const render::GpuModel* m, int times = 1) {
        if (!m) return;
        for (const render::GpuModel::MeshInfo& mesh : m->meshes())
            if (mesh.lod == lod)
                for (const scene::Primitive& p : mesh.primitives) n += size_t(p.index_count / 3) * size_t(times);
    };
    add(body_.get());
    for (size_t k = 0; k < 4; ++k) {
        add(tyres_[k].get()), add(bands_[k].get());
        add(rims_[k].get(), lod == 0 && showroom_rims_ ? copies : 1);
    }
    return n;
}

float car_shadow_bias(const sim::VehicleState& s, const sim::Vec3& center, const sim::Vec3& eye,
                      const sim::TrackQuery* road) {
    constexpr float base = 0.02f;
    if (!road) return base;
    // On a kerb the plane through the wheels cuts into the upper pavement. Measure
    // the step perpendicular to the local road so a continuous bank adds no bias.
    const sim::SurfaceHit h = road->probe(center.x, center.z, center.y + 0.3f);
    if (!h.hit || h.normal.y < 0.5f) return base;
    const sim::Vec3 ground{center.x, h.height, center.z};
    float low = 0, high = 0;
    for (const auto& w : s.wheels) {
        const float d = (w.contact - ground).dot(h.normal);
        low = std::min(low, d);
        high = std::max(high, d);
    }
    // Scaling about the eye closes this much of the normal distance to the
    // pavement. Limit the pull for low cameras and distant cars behind barriers.
    const sim::Vec3 view = eye - ground;
    const float height = view.dot(h.normal);
    if (height <= 0 || high - low <= base * height) return base;
    const float limit = std::min(0.15f, 1.0f / view.length());
    return std::max(base, std::min(limit, std::min(high - low, 0.2f) / height));
}

size_t CarVisual::add_items(std::vector<render::DrawItem>& items, const sim::VehicleState& s,
                            const sim::VehicleSetup& setup, const render::Vec3& eye, const CarLook& look) const {
    const int lod = look.nearest ? 0 : level(s, eye, look);
    if (shadow_params_.enabled && (shadow_[0] || shadow_[1])) {
        // Ground frame: the plane through the four wheel contacts, the car's heading.
        sim::Vec3 c, fwd, rgt;
        contact_frame(s, c, fwd, rgt);
        render::Vec3 f = render::normalize(render::Vec3{-float(fwd.x), -float(fwd.y), -float(fwd.z)}); // car +Z = back
        render::Vec3 rr = render::normalize(render::Vec3{float(rgt.x), float(rgt.y), float(rgt.z)});
        render::Vec3 up = render::normalize(render::cross(f, rr));
        rr = render::normalize(render::cross(up, f));
        if (render::length(f) > 0.5f && up.y > 0.3f) {
            render::Mat4 g; // columns: right (x), up (y), back (z), origin 2 cm above the plane
            render::Vec3 o = render::Vec3{float(c.x), float(c.y), float(c.z)} + up * 0.02f;
            for (int i = 0; i < 3; ++i) {
                g.at(i, 0) = (&rr.x)[i], g.at(i, 1) = (&up.x)[i], g.at(i, 2) = (&f.x)[i], g.at(i, 3) = (&o.x)[i];
            }
            // Light shear in the ground frame: x' = x + dx y, y' = 0, z' = z + dz y.
            auto shear = [&](const render::Vec3& d) {
                render::Mat4 sh;
                sh.at(0, 1) = render::dot(d, rr);
                sh.at(1, 1) = 1e-3f; // flattened (kept invertible for the normal matrix)
                sh.at(2, 1) = render::dot(d, f);
                return sh;
            };
            render::Mat4 sh = shear(shadow_params_.shear);
            render::Mat4 flat;
            flat.at(1, 1) = 1e-3f;
            // Move along the view rays, leaving screen positions unchanged. The
            // headlamp pool extends well beyond the car, so keep its usual bias.
            auto biased = [&](float pull) {
                const float k = 1 - pull;
                return render::translate(eye) * render::scale({k, k, k}) *
                       render::translate(render::Vec3{0, 0, 0} - eye) * g;
            };
            const render::Mat4 projected = biased(car_shadow_bias(s, c, {eye.x, eye.y, eye.z}, look.shadow_road));
            // GT3 draws them before the body (node 1, then 5, then 6), so the body and wheels
            // cover them: each is drawn whole at its place (in_order), ahead of the body items
            // (presentation §I7).
            auto shadow = [&](const render::GpuModel* m, const render::Mat4& t, float alpha) {
                render::DrawItem it{m, t, lod};
                it.alpha = alpha;
                it.in_order = true;
                it.far_whole = true;
                items.push_back(it);
            };
            for (int k = 0; shadow_[0] && look.cast_shadow && k < look.lamp_shadows && k < 4; ++k)
                if (look.lamp_alpha[k] > 0.01f)
                    shadow(shadow_[0].get(), projected * shear(look.lamp_shear[k]), look.lamp_alpha[k]);
            if (shadow_[0] && look.cast_shadow && look.lamp_shadows == 0 && look.shadow > 0.01f)
                shadow(shadow_[0].get(), projected * sh, look.shadow); // > 1: blend clamps
            if (shadow_[2] && look.headlamp_pool) shadow(shadow_[2].get(), biased(0.02f) * flat, 1);
            if (shadow_[1]) shadow(shadow_[1].get(), projected * flat, look.cast_shadow ? 1.0f : 0.85f);
        }
    }
    const size_t body = items.size();
    add_body_items(items, s, setup, look, {}, lod, true);
    return body;
}

bool CarVisual::road_mirror(const sim::VehicleState& s, render::Mat4& out) {
    sim::Vec3 c, fwd, rgt;
    contact_frame(s, c, fwd, rgt);
    // Up = back x right (as the shadows' ground frame).
    render::Vec3 n = render::normalize(render::cross(render::Vec3{-float(fwd.x), -float(fwd.y), -float(fwd.z)},
                                                     render::Vec3{float(rgt.x), float(rgt.y), float(rgt.z)}));
    if (!(n.y > 0.3f)) return false;
    render::Vec3 p{float(c.x), float(c.y), float(c.z)};
    float pn = render::dot(p, n);
    out = render::Mat4{};
    const float N[3] = {n.x, n.y, n.z};
    for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 3; ++k) out.at(r, k) = (r == k ? 1.0f : 0.0f) - 2.0f * N[r] * N[k];
        out.at(r, 3) = 2.0f * pn * N[r];
    }
    return true;
}

bool CarVisual::add_mirror_items(std::vector<render::DrawItem>& items, const sim::VehicleState& s,
                                 const sim::VehicleSetup& setup, const render::Vec3& eye,
                                 const CarLook& look) const {
    render::Mat4 m;
    if (!road_mirror(s, m)) return false;
    add_body_items(items, s, setup, look, m, look.nearest ? 0 : level(s, eye, look), false);
    return true;
}

CarVisual::WheelLook CarVisual::wheel_look(int i, int lod, const render::Mat4& at, const render::Mat4& hub,
                                           const sim::WheelState& w, const CarLook& look) const {
    WheelLook out;
    if (!look.wheels) return out;
    const WheelView& v = *look.wheels;
    const size_t axle = size_t(i >> 1);
    const bool right = (i & 1) != 0;
    // The wheel's level from its size on screen; its outer face in view when the eye is beyond the
    // face's plane in the wheel's frame (steered and cambered, before the spin).
    const render::Vec3 centre = at.transform_point({0, 0, 0});
    const int detail = wheel_detail(v.proj.at(0, 0), wheel_bound_[axle], -v.view.transform_point(centre).z);
    const render::Vec3 eye = render::inverse(hub).transform_point(v.eye);
    // (The rim's faces need not lie either side of the hub's origin: split them at its middle.)
    const RimDisc& disc = rim_discs_[size_t(i)];
    out.eye_minus_x = eye.x < 0.5f * (disc.min_x + disc.max_x);
    const float half_width = 0.5f * wheel_width_[axle];
    const bool outer = right ? eye.x > half_width : eye.x < -half_width;
    out.parts = detail < 2 && outer;
    if (detail < 2) out.glow = brake_glow_fix(w.brake_heat, v.env.glow_gain);
    // The blur's turn, from the wheel centre's movement on screen since the last frame.
    float turn = 0;
    if (v.blur && look.wheel_track) {
        const float moved = hub_moved_on_screen(look.wheel_track->ndc[size_t(i)], v.proj * v.view, centre);
        turn = wheel_blur_turn(w.spin_step, moved, v.env);
    }
    if (turn == 0) return out;
    if (look.focus && detail < 2 && tread_blur_wanted(tyre_flags_, outer)) {
        out.tread = true;
        out.tread_shifts = tread_blur_shifts(turn, tyre_repeats_, right);
    }
    if (detail < 3) out.turn = turn;
    if (outer && detail < 3) {
        const bool glb = (glb_rim_lods_[axle] & (1u << lod)) != 0;
        out.rim = rim_blur(look.focus, glb, rim_spin_texture_[axle] >= 0, turn, turning_rims_[size_t(i)] != nullptr);
        if (out.rim == 1) out.rim_angles = rim_blur_angles(turn, right);
    }
    return out;
}

// Hub in the car frame: the sim's rest hub (y = tyre radius over the ground-level origin)
// plus the suspension travel from the static pose (+ = compressed: up into the arch;
// airborne = max droop). The body mesh is lifted by the ride height (see body_lift).
render::Vec3 CarVisual::wheel_place(int i, const sim::VehicleState& s, const sim::VehicleSetup& setup) const {
    render::Vec3 c = wheel_center_[size_t(i)];
    const sim::VehicleSetup::Wheel& sw = setup.wheels[size_t(i)];
    c.y = sw.rest_center.y + (s.wheels[size_t(i)].suspension - sw.static_suspension);
    return c;
}

// GT3 turns a wheel by its steering (and half a turn for a right wheel: ours are built
// turned), then by its camber about the z axis of that frame (so the other way round in
// ours for a right wheel), then by its spin.
render::Mat4 CarVisual::wheel_turn(int i, const sim::WheelState& w) {
    return render::rotate_y(-w.steer_angle) * render::rotate_z((i & 1) ? -w.camber : w.camber);
}

CarOccluder CarVisual::occluder(const sim::VehicleState& s, const sim::VehicleSetup& setup) const {
    CarOccluder out(occluder_, body_matrix(s, setup));
    const render::Mat4 world = car_matrix(s);
    for (int i = 0; i < 4; ++i)
        if (tyres_[size_t(i)] || rims_[size_t(i)]) // (the size it is built at: WheelSpec's)
            out.add_wheel(world * render::translate(wheel_place(i, s, setup)) * wheel_turn(i, s.wheels[size_t(i)]),
                          wheel_center_[size_t(i)].y, wheel_width_[size_t(i >> 1)]);
    return out;
}

void CarVisual::add_body_items(std::vector<render::DrawItem>& items, const sim::VehicleState& s,
                               const sim::VehicleSetup& setup, const CarLook& look, const render::Mat4& pre,
                               int lod, bool wheel_fx) const {
    render::Mat4 world = pre * car_matrix(s);
    auto styled = [&](render::DrawItem it) {
        it.far_whole = true; // (GT3's cars pass: its node box test drops a model reaching past the far plane)
        for (int k = 0; k < 3; ++k) it.light_scale[k] = look.light_scale[k];
        it.reflection_scale = look.reflection;
        it.lamp = look.lamp;
        it.lights = look.lights;
        return it;
    };
    const render::GpuModel* body = look.brake_now && body_brake_ ? body_brake_.get() : body_.get();
    items.push_back(styled({body, world * render::translate({0, body_lift(setup), 0}), lod}));
    if (!morphs_.empty()) {
        Morph& mo = morph_of(look.slot, look.instance);
        const gtm1::CarCallback v = car_callback_values(s, setup);
        if (!mo.built || v != mo.values) {
            std::vector<scene::Mesh> meshes;
            for (const gtm1::MorphDraws& md : morphs_)
                for (scene::Mesh& m : md.meshes(v)) meshes.push_back(std::move(m));
            mo.gpu->update_geometry(meshes);
            mo.values = v, mo.built = true;
        }
        std::vector<render::GpuModel::TextureUpdate> updates;
        for (MorphClut& c : mo.cluts)
            for (u32 r : c.set.textures.refresh())
                if (r < c.texture.size() && c.texture[r] >= 0) updates.push_back({size_t(c.texture[r]), c.set.textures.rgba(r)});
        if (!updates.empty()) mo.gpu->update_textures(updates);
        items.push_back(styled({mo.gpu.get(), world * render::translate({0, body_lift(setup), 0}), lod}));
    }
    for (int i = 0; i < 4; ++i) {
        const size_t k = size_t(i);
        if (!tyres_[k] && !rims_[k]) continue;
        const sim::WheelState& w = s.wheels[k];
        const float camber = (i & 1) ? -w.camber : w.camber;
        const render::Mat4 at = world * render::translate(wheel_place(i, s, setup));
        const render::Mat4 hub = at * wheel_turn(i, w);
        const render::Mat4 spun = hub * render::rotate_x(-w.spin_angle);
        const WheelLook wl = wheel_fx ? wheel_look(i, lod, at, hub, w, look) : WheelLook{};
        // GT3's order: the tyre, the rotor and caliper, the tyre's black faces with the rotor's
        // glow, then the rim. The parts are drawn whole before the tyre's opaque faces (in_order),
        // which then cover the caliper's soft shadow where it wrote no depth, as in GT3.
        // Showroom wheels at LOD 0: the modelled rim, blurred by copies of it turned back over the
        // blur's turn (GT3's copies of a flat rim's image as geometry: DrawItem::spin_turn), with
        // the brake parts behind it.
        const bool modelled = lod == 0 && showroom_rims_;
        const bool moved_in = modelled && showroom_brakes_[k];
        const render::GpuModel* parts = moved_in ? showroom_brakes_[k].get() : brakes_[k].get();
        const render::GpuModel* glow = moved_in ? showroom_glows_[k].get() : glows_[k].get();
        if (wl.parts && parts) {
            render::DrawItem it = styled({parts, hub, 0});
            it.in_order = true;
            items.push_back(it);
        }
        if (tyres_[k]) {
            render::DrawItem it = styled({tyres_[k].get(), spun, lod});
            if (wl.tread) {
                it.wheel_blur = 1;
                for (size_t j = 0; j < 3; ++j) it.wheel_steps[j] = wl.tread_shifts[j];
            }
            items.push_back(it);
        }
        if (wl.glow > 0 && glow) {
            render::DrawItem it = styled({glow, spun, 0});
            it.tint = wl.glow; // GS ALPHA 0x68: Cs x FIX + Cd (the glow texture's alpha is 0x80)
            it.no_fog = true;
            items.push_back(it);
        }
        if (const render::GpuModel* rim = rims_[k].get()) {
            const int rim_fx = modelled ? 0 : wl.rim;
            if (rim_fx == 3) rim = turning_rims_[k].get(); // (a glTF rim's turning rim)
            render::DrawItem it = styled({rim, spun, lod});
            if (modelled && look.spin_copies) it.spin_turn = wl.turn;
            if (rim_fx == 1) {
                it.wheel_blur = 2;
                it.wheel_blur_lod = rim_blur_lod(rim_width_[k >> 1]);
                // GT3 tests the blurred image's own alpha (the spokes' coverage x 0x80) at the rim
                // programs' AREF 0x20; our rims' cut-out copies (alpha 0 or 1) average to the coverage.
                it.wheel_blur_alpha_ref = 0x20 / 128.0f;
                it.wheel_steps = wl.rim_angles;
            } else if (rim_fx == 2) {
                it.texture = rim->sampled_texture(size_t(rim_spin_texture_[k >> 1]));
            }
            items.push_back(it);
            // The copies' filter mask (ours): the rim's disc and sidewall for the face towards the
            // eye (spin_masks_), not the copies drawn again; in the hub frame (steered and
            // cambered, not spun).
            const auto& mask = spin_masks_[k][wl.eye_minus_x ? 0 : 1];
            if (modelled && look.spin_copies && wl.turn != 0 && mask) {
                render::DrawItem m = styled({mask.get(), hub, 0});
                m.spin_mask_shape = true;
                items.push_back(m);
            }
        }
        // The arch shade: turned by the camber, not by the steering (GT3).
        if (bands_[k]) items.push_back(styled({bands_[k].get(), at * render::rotate_z(camber), lod}));
    }
}

} // namespace gt3r::race
