// The online lobby's car and course pickers (see online_pickers.h).

#include "app/disc_text.h"
#include "app/online_pickers.h"

#include "app/app.h"
#include "app/ui.h"
#include "base/file.h"
#include "base/frame_clock.h"
#include "base/log.h"
#include "formats/course/ai_lines.h"
#include "formats/course/course_file.h"
#include "formats/course/road.h"
#include "formats/model/car_model.h"
#include "formats/model/wheel_spec.h"
#include "formats/png_reader.h"
#include "game/data/car_database.h"
#include "game/gt_mode_menu.h"
#include "game/gt_mode_mods.h"
#include "game/net_car.h"
#include "menu/flow/menu_set.h"
#include "menu/flow/menu_sound.h"
#include "menu/flow/options.h"
#include "race/backend.h"
#include "race/custom_paints.h"
#include "race/paint.h"
#include "render/gpu_model.h"
#include "render/showroom.h"
#include "render/view3d.h"
#include "sim/car_spec.h"
#include "video/ipu.h"
#include "vfs/vfs.h"

#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace gt3r {

namespace {

std::string ascii(const std::string& s) {
    std::string out;
    for (unsigned char c : s)
        if (c >= 0x20 && c < 0x7F) out += char(c);
    return out;
}

// The aspect-kept rectangle of an `aspect` (w / h) picture centred in `dst`.
SDL_FRect fit(const SDL_FRect& dst, float aspect) {
    if (aspect <= 0 || dst.h <= 0) return dst;
    SDL_FRect r = dst;
    if (dst.w / dst.h > aspect) r.w = dst.h * aspect;
    else r.h = dst.w / aspect;
    r.x = dst.x + (dst.w - r.w) * 0.5f;
    r.y = dst.y + (dst.h - r.h) * 0.5f;
    return r;
}

// A static RGBA texture of `rgba`, blended and smoothly scaled, or null.
SDL_Texture* rgba_texture(App& app, int width, int height, const std::vector<u32>& rgba) {
    SDL_Texture* t = SDL_CreateTexture(app.renderer(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, width, height);
    if (t) {
        SDL_UpdateTexture(t, nullptr, rgba.data(), width * 4);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
    }
    return t;
}

} // namespace

int course_grid_size(const Vfs& vfs, const std::string& course) {
    std::optional<Bytes> f = vfs.read(course_file_path(vfs, course));
    if (!f) return 0;
    try {
        const course::CourseFile cf = course::CourseFile::parse(*f);
        return int(course::Road::parse(cf.section(*f, course::kSlotRoad)).grid.size());
    } catch (const std::exception& e) {
        LOG_WARN("%s's start grid: %s", course.c_str(), e.what());
        return 0;
    }
}

int course_field_size(const Vfs& vfs, const std::string& course) {
    std::optional<Bytes> f = vfs.read(course_file_path(vfs, course));
    if (!f) return 0;
    try {
        const course::CourseFile cf = course::CourseFile::parse(*f);
        const int grid = int(course::Road::parse(cf.section(*f, course::kSlotRoad)).grid.size());
        if (grid <= 0) return 0;
        const ByteSpan lines = cf.section(*f, course::kSlotAiLines);
        bool line = false;
        if (!lines.empty())
            for (const course::AiLine& l : course::AiLines::parse(lines).lines) line = line || !l.points.empty();
        return line ? kMaxFieldCars : std::min(grid, 8);
    } catch (const std::exception& e) {
        LOG_WARN("%s's start grid: %s", course.c_str(), e.what());
        return 0;
    }
}

u32 arcade_course_length(const game::GtData& data, const std::string& label) {
    for (const auto& [game_name, list] : data.arcade_courses)
        for (const game::GtData::ArcadeCourse& c : list)
            if (c.course == label && c.length_m) return c.length_m;
    return 0;
}

float course_lap_length(const Vfs& vfs, const std::string& course) {
    std::optional<Bytes> f = vfs.read(course_file_path(vfs, course));
    if (!f) return 0;
    try {
        const course::CourseFile cf = course::CourseFile::parse(*f);
        return course::Road::parse(cf.section(*f, course::kSlotRoad)).length;
    } catch (const std::exception& e) {
        LOG_WARN("%s's lap length: %s", course.c_str(), e.what());
        return 0;
    }
}

void picker_sound(App& app, const char* name) {
    static menu::flow::MenuSounds* sounds = nullptr; // kept for the app's life (like the menus' own)
    static bool tried = false;
    if (!tried && app.vfs()) {
        tried = true;
        sounds = new menu::flow::MenuSounds;
        if (!sounds->load(*app.vfs())) LOG_WARN("online pickers: no menu sound effects");
    }
    if (!sounds || !sounds->loaded()) return;
    sounds->set_enabled(menu::flow::option_value(&app.config(), "menu_se") != "off");
    sounds->play(app.audio().voices(), name);
}

// --- disc art ---

// The maker's entry in `refs`: by its whole name, else by its first word ("MERCEDES-BENZ").
template <class Map>
const typename Map::mapped_type* find_maker(const Map& refs, const std::string& maker) {
    auto it = refs.find(maker_key(maker));
    if (it == refs.end()) {
        size_t end = maker.find_first_of(" -");
        if (end != std::string::npos) it = refs.find(maker_key(maker.substr(0, end)));
    }
    return it == refs.end() ? nullptr : &it->second;
}

struct PickerArt::Ref {
    int scene = -1, image = -1;
    SDL_FRect uv{0, 0, 1, 1};
    float aspect = 1;
};

struct PickerArt::Art {
    std::vector<std::unique_ptr<menu::flow::MenuSet>> sets;
    std::vector<const menu::MenuScene*> scenes;
    std::map<std::string, Ref> car_icons, course_icons, course_maps, course_logos;
    std::map<std::string, Ref> makers, tuner_logos; // by maker_key()
    std::map<std::string, Ref> class_logos;        // "class_c" ... "class_dirt", "home_garage"
    std::map<std::string, int> maker_region;       // by maker_key(): index into region_flags
    std::vector<Ref> region_flags;
    Ref reflection;
    video::CoursePreviews previews;
    bool previews_ok = false;
    std::map<std::string, std::string> mod_stills; // a mod course's picture (a PNG's path)
};

PickerArt::PickerArt() = default;

PickerArt::~PickerArt() { clear(); }

void PickerArt::clear() {
    for (auto& [k, t] : textures_)
        if (t) SDL_DestroyTexture(t);
    for (auto& [k, t] : stills_)
        if (t) SDL_DestroyTexture(t);
    textures_.clear();
    stills_.clear();
    art_.reset();
    loaded_ = false;
}

void PickerArt::load(App& app) {
    if (loaded_) return;
    loaded_ = true;
    art_ = std::make_unique<Art>();
    if (!app.vfs()) return;
    Art& a = *art_;
    menu::flow::FileReader read = menu::flow::vfs_reader(*app.vfs());
    std::string lang = app.language();
    if (!app.vfs()->exists("menu/" + lang + "/arcade1.pmb")) lang = text::language_code(app.vfs()->region().default_language());
    auto ref_of = [](int scene, const menu::Element& e) {
        Ref r;
        r.scene = scene;
        r.image = int(e.image->image);
        const auto& uv = e.image->uv;
        float u0 = std::min({uv[0], uv[2], uv[4], uv[6]}), u1 = std::max({uv[0], uv[2], uv[4], uv[6]});
        float v0 = std::min({uv[1], uv[3], uv[5], uv[7]}), v1 = std::max({uv[1], uv[3], uv[5], uv[7]});
        r.uv = {u0, v0, u1 - u0, v1 - v0};
        r.aspect = e.h > 0 ? e.w / e.h : 1;
        return r;
    };
    // Every image element of a page (all layers), by name.
    auto page = [&](const std::string& set_name, const char* page_name,
                    const std::function<void(const menu::Element&, const Ref&)>& each) {
        menu::flow::MenuSet* set = nullptr;
        for (auto& s : a.sets)
            if (s->name() == set_name) set = s.get();
        if (!set) {
            try {
                a.sets.push_back(std::make_unique<menu::flow::MenuSet>(read, set_name, lang));
                set = a.sets.back().get();
            } catch (const std::exception& e) {
                LOG_WARN("online pickers: menu set %s: %s", set_name.c_str(), e.what());
                return;
            }
        }
        menu::flow::MenuSet::PageRef ref = set->page(page_name);
        if (!ref) {
            LOG_WARN("online pickers: no menu page %s", page_name);
            return;
        }
        int scene = int(a.scenes.size());
        a.scenes.push_back(ref.scene);
        for (const menu::Layer& l : ref.layout().layers)
            for (const menu::Element& e : l.elements)
                if (e.image && e.image->image < ref.scene->images().size()) each(e, ref_of(scene, e));
    };
    auto ends = [](const std::string& s, const char* suffix) {
        size_t n = std::strlen(suffix);
        return s.size() > n && s.compare(s.size() - n, n, suffix) == 0;
    };
    // Arcade car page: "<car>_mini" strip icons; "car" is the showroom's reflection map.
    page("arcade", "ar/select_car", [&](const menu::Element& e, const Ref& r) {
        if (ends(e.name, "_mini")) a.car_icons[e.name.substr(0, e.name.size() - 5)] = r;
        else if (e.name == "car") a.reflection = r;
    });
    // Arcade course page: "<course>_mini" icons, "<course>_logo" logos, "<course>" maps.
    std::map<std::string, Ref> others;
    page("arcade", "ar/select_course", [&](const menu::Element& e, const Ref& r) {
        if (ends(e.name, "_mini")) a.course_icons[e.name.substr(0, e.name.size() - 5)] = r;
        else if (ends(e.name, "_logo")) a.course_logos[e.name.substr(0, e.name.size() - 5)] = r;
        else others[e.name] = r;
    });
    const data::CarDatabase* mods = game::mod_menu::database(read);
    if (mods)
        for (const data::ModCourse& c : mods->mod_courses()) a.mod_stills[c.label] = c.picture;
    for (const auto& [name, r] : others)
        if (a.course_icons.count(name) || a.mod_stills.count(name)) a.course_maps[name] = r;
    // Arcade class page: "<class>_logo" (250 x 130) per class and the home garage.
    page("arcade", "ar/select_class", [&](const menu::Element& e, const Ref& r) {
        if (ends(e.name, "_logo")) a.class_logos[e.name.substr(0, e.name.size() - 5)] = r;
    });
    // GT Mode's car dealers (gt_mode.mbl): "cd/cd" lists the regions (Japan, USA, Germany,
    // ...), each region page its dealers: item "dealer<n>" links "cd/cd_<region>_<maker>",
    // and its layer (str80, "s_0<n>") holds the maker's logo "logo<n>" (475 x 190); the
    // region page's "flag" is the country's flag.
    page("gt_mode", "cd/cd", [](const menu::Element&, const Ref&) {});
    for (auto& set : a.sets) {
        if (set->name() != "gt_mode") continue;
        menu::flow::MenuSet::PageRef top = set->page("cd/cd");
        if (!top.flow) break;
        for (const menu::MblItem& region : top.flow->items) {
            menu::flow::MenuSet::PageRef rp = set->page(region.link);
            if (!rp || !rp.flow) continue;
            int scene = int(a.scenes.size());
            a.scenes.push_back(rp.scene);
            int ri = int(a.region_flags.size());
            Ref flag;
            for (const menu::Layer& l : rp.layout().layers)
                for (const menu::Element& e : l.elements)
                    if (e.name == "flag" && e.image) flag = ref_of(scene, e);
            a.region_flags.push_back(flag);
            for (const menu::MblItem& it : rp.flow->items) {
                if (it.link.size() <= region.link.size() + 1) continue;
                std::string maker = maker_key(it.link.substr(region.link.size() + 1));
                for (const menu::Layer& l : rp.layout().layers)
                    if (l.name == it.str80)
                        for (const menu::Element& e : l.elements)
                            if (e.name.rfind("logo", 0) == 0 && e.image &&
                                e.image->image < rp.scene->images().size()) {
                                a.makers[maker] = ref_of(scene, e);
                                a.maker_region[maker] = ri;
                            }
            }
        }
    }
    // Makers without a dealer (tuners such as Mines or Spoon): the tune shop's logos
    // (ts/ts, 300 x 100). Only exact names: the shop shows tuners (Nissan's is Nismo's).
    page("gt_mode", "ts/ts", [&](const menu::Element& e, const Ref& r) {
        if (std::fabs(e.w - 300) < 1 && std::fabs(e.h - 100) < 1) a.tuner_logos.emplace(maker_key(e.name), r);
    });
    a.previews_ok = a.previews.load(*app.vfs());
    LOG_INFO("online pickers: %zu car icons, %zu maker logos, %zu course icons, %zu course stills",
             a.car_icons.size(), a.makers.size(), a.course_icons.size(),
             a.previews_ok ? a.previews.entries().size() : size_t(0));
}

SDL_Texture* PickerArt::texture(App& app, int scene, int image) {
    auto key = std::make_pair(scene, image);
    if (auto it = textures_.find(key); it != textures_.end()) return it->second;
    SDL_Texture* t = nullptr;
    const menu::MenuImage& img = art_->scenes[size_t(scene)]->images()[size_t(image)];
    if (!img.rgba.empty()) t = rgba_texture(app, int(img.width), int(img.height), img.rgba);
    textures_[key] = t;
    return t;
}

namespace {

const PickerArt::Image kNoImage{};

template <class Refs>
const typename Refs::mapped_type* lookup(const Refs& refs, const std::string& name) {
    auto it = refs.find(name);
    if (it == refs.end() && !name.empty() && name[0] == '_') it = refs.find(name.substr(1));
    if (it == refs.end()) it = refs.find("_" + name);
    return it == refs.end() ? nullptr : &it->second;
}

} // namespace

bool PickerArt::draw_ref(App& app, const Ref* r, const SDL_FRect& dst, float alpha, float bright) {
    if (!r) return false;
    SDL_Texture* t = texture(app, r->scene, r->image);
    if (!t) return false;
    float tw = 0, th = 0;
    SDL_GetTextureSize(t, &tw, &th);
    SDL_FRect src{r->uv.x * tw, r->uv.y * th, r->uv.w * tw, r->uv.h * th};
    SDL_FRect d = fit(dst, r->aspect);
    SDL_SetTextureAlphaModFloat(t, std::clamp(alpha, 0.0f, 1.0f));
    SDL_SetTextureColorModFloat(t, bright, bright, bright);
    SDL_RenderTexture(app.renderer(), t, &src, &d);
    SDL_SetTextureColorModFloat(t, 1, 1, 1);
    return true;
}

bool PickerArt::car_icon(App& app, const std::string& car, const SDL_FRect& dst, float alpha, float bright) {
    load(app);
    return draw_ref(app, lookup(art_->car_icons, car), dst, alpha, bright);
}

bool PickerArt::has_car_icon(App& app, const std::string& car) {
    load(app);
    return lookup(art_->car_icons, car) != nullptr;
}

bool PickerArt::course_icon(App& app, const std::string& course, const SDL_FRect& dst, float alpha) {
    load(app);
    return draw_ref(app, lookup(art_->course_icons, course), dst, alpha);
}

bool PickerArt::course_map(App& app, const std::string& course, const SDL_FRect& dst, float alpha) {
    load(app);
    return draw_ref(app, lookup(art_->course_maps, course), dst, alpha);
}

bool PickerArt::course_logo(App& app, const std::string& course, const SDL_FRect& dst, float alpha) {
    load(app);
    return draw_ref(app, lookup(art_->course_logos, course), dst, alpha);
}

bool PickerArt::maker_logo(App& app, const std::string& maker, const SDL_FRect& dst, float alpha) {
    load(app);
    const Ref* r = find_maker(art_->makers, maker);
    if (!r)
        if (auto it = art_->tuner_logos.find(maker_key(maker)); it != art_->tuner_logos.end()) r = &it->second;
    return draw_ref(app, r, dst, alpha);
}

int PickerArt::maker_region(App& app, const std::string& maker) {
    load(app);
    const int* r = find_maker(art_->maker_region, maker);
    return r ? *r : -1;
}

bool PickerArt::region_flag(App& app, int region, const SDL_FRect& dst, float alpha) {
    load(app);
    if (region < 0 || size_t(region) >= art_->region_flags.size()) return false;
    const Ref& r = art_->region_flags[size_t(region)];
    return r.scene >= 0 && draw_ref(app, &r, dst, alpha);
}

bool PickerArt::course_still(App& app, const std::string& course, const SDL_FRect& dst, bool cover, float alpha) {
    load(app);
    const auto mod = art_->mod_stills.find(course);
    if (!art_->previews_ok && mod == art_->mod_stills.end()) return false;
    auto it = stills_.find(course);
    if (it == stills_.end()) {
        SDL_Texture* t = nullptr;
        video::RgbaImage own;
        if (mod != art_->mod_stills.end() && !mod->second.empty()) {
            try {
                if (const std::optional<Bytes> file = read_host_file(mod->second)) {
                    PngImage png = decode_png(*file);
                    own = {int(png.width), int(png.height), std::move(png.rgba)};
                }
            } catch (const std::exception& e) {
                LOG_WARN("course picture %s: %s", mod->second.c_str(), e.what());
            }
        }
        const video::RgbaImage* img = !own.rgba.empty() ? &own : art_->previews_ok ? art_->previews.image(course) : nullptr;
        if (img) t = rgba_texture(app, img->width, img->height, img->rgba);
        it = stills_.emplace(course, t).first;
    }
    SDL_Texture* t = it->second;
    if (!t) return false;
    float tw = 0, th = 0;
    SDL_GetTextureSize(t, &tw, &th);
    // The stills are 640 x 448 frames shown at 4:3.
    const float aspect = 4.0f / 3.0f;
    SDL_FRect src{0, 0, tw, th}, d = dst;
    if (cover) {
        float da = dst.w / std::max(dst.h, 1.0f);
        if (da > aspect) { // wider: crop top and bottom
            float h = th * aspect / da;
            src = {0, (th - h) * 0.5f, tw, h};
        } else {
            float w = tw * da / aspect;
            src = {(tw - w) * 0.5f, 0, w, th};
        }
    } else {
        d = fit(dst, aspect);
    }
    SDL_SetTextureAlphaModFloat(t, std::clamp(alpha, 0.0f, 1.0f));
    SDL_RenderTexture(app.renderer(), t, &src, &d);
    return true;
}

bool PickerArt::class_logo(App& app, int cls, const SDL_FRect& dst, float alpha) {
    load(app);
    static const char* const kKeys[] = {"home_garage", "class_c", "class_b", "class_a", "class_s", "class_dirt"};
    if (cls < 0 || cls > 5) return false;
    auto it = art_->class_logos.find(kKeys[cls]);
    return it != art_->class_logos.end() && draw_ref(app, &it->second, dst, alpha);
}

PickerArt::Image PickerArt::reflection_map(App& app) {
    load(app);
    const Ref& r = art_->reflection;
    if (r.scene < 0) return kNoImage;
    const menu::MenuImage& img = art_->scenes[size_t(r.scene)]->images()[size_t(r.image)];
    if (img.rgba.empty()) return kNoImage;
    return {img.width, img.height, &img.rgba};
}

// --- the turning car ---

struct CarTurntable::State {
    render::GpuContext* gpu = nullptr;
    std::unique_ptr<render::View3D> view, mirror;
    std::unique_ptr<render::GpuModel> model;
    float bmin[3]{}, bmax[3]{};
    std::string shown, shown_car; // key of the loaded model, its car label
    std::string want;
    int rest = 0;
    render::ShowroomCamera cam;
    bool cam_tried = false;
    SDL_GPUTexture* env = nullptr;
    bool env_tried = false;
    // The arcade showroom's motion (menus §9.5): yaw spinning up from its start, the
    // distance springing out; `frames` drives the fade-in.
    float yaw = 190, yaw_v = 0, dist = 0.4f, dist_v = 0;
    int frames = 0;
    u64 ticks = 0;
};

CarTurntable::CarTurntable() = default;

CarTurntable::~CarTurntable() {
    if (s_ && s_->env && s_->gpu) SDL_ReleaseGPUTexture(s_->gpu->device(), s_->env);
}

bool CarTurntable::draw(App& app, const SDL_FRect& dst, const data::CarDatabase& db, const PickerCar& car, int paint,
                        PickerArt& art) {
    if (!app.gpu() || !app.vfs() || dst.w < 8 || dst.h < 8) return false;
    if (!s_) s_ = std::make_unique<State>();
    State& s = *s_;
    s.gpu = app.gpu();
    if (!s.cam_tried) {
        s.cam_tried = true;
        if (std::optional<Bytes> f = app.vfs()->read("menu/showroom_single.fbi")) s.cam = render::parse_showroom_camera(*f);
    }
    if (!s.env_tried) {
        s.env_tried = true;
        PickerArt::Image img = art.reflection_map(app);
        if (img.rgba && img.width >= 16 && img.height >= 16) {
            render::Uploader up(app.gpu()->device());
            s.env = up.texture_rgba(img.width, img.height, img.rgba->data(), true);
            if (!up.submit()) s.env = nullptr;
        }
    }
    std::string key = car.label + "#" + std::to_string(paint) + "#" + car.wheel;
    if (key != s.want) {
        s.want = key;
        s.rest = 0;
        if (car.label != s.shown_car) { // a new car: nothing until it has loaded, then the intro
            s.model.reset();
            s.shown.clear();
        }
    }
    // The model loads once the choice has rested (scrolling through the strip stays quick).
    if (s.shown != s.want && ++s.rest >= (s.model ? 3 : 8)) {
        bool new_car = car.label != s.shown_car;
        s.shown = s.want;
        s.shown_car = car.label;
        s.model.reset();
        std::optional<Bytes> file;
        bool menu_model = false;
        if (!car.model.empty()) {
            // Menu cars load menu/cars/<model> (the showroom's own models), the race files as a fallback.
            file = app.vfs()->read("menu/cars/" + car.model);
            menu_model = file.has_value();
            if (!file) file = app.vfs()->read("cars/day/" + car.model);
        }
        if (file) try {
                CarModelOptions opt;
                opt.lod = 0;
                opt.menu_tyres = true;
                opt.paint = paint;
                opt.frame_alpha_reflection = app.per_pixel_reflections();
                opt.wheel_spec = race::car_setup_from_database(db, car.label).wheels;
                opt.body_mod = body_mod_for_car(db, car.label, paint, data::CarScene::Menu);
                std::optional<Bytes> wheel_file;
                if (!car.wheel.empty()) wheel_file = app.vfs()->read("wheel/" + car.wheel);
                else if (!opt.body_mod.wheel.empty()) wheel_file = app.vfs()->read("wheel/" + opt.body_mod.wheel);
                if (wheel_file) opt.wheel_override = *wheel_file;
                // A fitted wheel goes on all four; else a mod car's own rear rim, when it has one.
                if (!car.wheel.empty()) opt.body_mod.fit_wheel(car.wheel);
                else if (opt.body_mod.own_rear_wheel() && !opt.body_mod.wheel_rear.empty())
                    if (auto rear = app.vfs()->read("wheel/" + opt.body_mod.wheel_rear))
                        opt.body_mod.rear_rim = std::make_shared<const Bytes>(std::move(*rear));
                // A menu rim with nothing to draw: the race car's.
                if (menu_model && !wheel_file)
                    opt.stand_in_rim = [&app, model = car.model] {
                        return race_rim([&app](const std::string& p) { return app.vfs()->read(p); }, model);
                    };
                if (menu_model) // (a texture pack's picture for the race's tyre)
                    opt.other_tyre = [&app, model = car.model] {
                        return race_tyre([&app](const std::string& p) { return app.vfs()->read(p); }, model);
                    };
                scene::Model m = load_car_model(*file, opt, car.model);
                // Showroom pose: the body rides q (ride height) above the floor, the wheels on it.
                if (auto spec = sim::build_car_spec(db, car.label)) stand_on_ground(m, spec->axle[0].ride_height);
                s.model = std::make_unique<render::GpuModel>(*app.gpu(), m);
                std::copy(m.bounds_min, m.bounds_min + 3, s.bmin);
                std::copy(m.bounds_max, m.bounds_max + 3, s.bmax);
            } catch (const std::exception& e) {
                LOG_WARN("online pickers: car %s: %s", car.label.c_str(), e.what());
            }
        if (new_car) {
            s.yaw = s.cam.valid ? s.cam.key(0x3E) : 190;
            s.yaw_v = 0;
            // Keep the full model visible as soon as the paint preview appears.
            s.dist = 1.0f, s.dist_v = 0;
            s.frames = 0;
            s.ticks = frame_clock::now_ns();
        }
    }
    if (!s.model) return false;
    // 60 Hz steps of the showroom's integrator: v += a / 60, v -= v c / 60, x += v / 60.
    u64 now = frame_clock::now_ns();
    int steps = std::clamp(int(double(now - s.ticks) / 1e9 * 60.0 + 0.5), 0, 30);
    if (steps > 0) s.ticks = now;
    const float yaw_a = s.cam.valid ? s.cam.key(0x42) : -10, damp = s.cam.valid ? s.cam.key(0x43) : 0.5f;
    for (int i = 0; i < steps; ++i) {
        s.dist_v += (1.0f - s.dist) * 6.0f / 60.0f; // the 2 -> 6 m spring, as a fraction of the framing
        s.dist_v -= s.dist_v * 6.0f / 60.0f;
        s.dist += s.dist_v / 60.0f;
        s.yaw_v += yaw_a / 60.0f;
        s.yaw_v -= s.yaw_v * damp / 60.0f;
        s.yaw += s.yaw_v / 60.0f;
        ++s.frames;
    }
    // Camera: the showroom's elevation and field of view, framed on the car.
    const float d2r = 3.14159265f / 180.0f;
    const float hfov = (s.cam.valid ? s.cam.key(0x4B) : 53.13f) * d2r;
    const float elev = (s.cam.valid ? -s.cam.key(0x3D) : 10.0f) * d2r;
    const float aspect = dst.w / dst.h;
    const float vfov = 2.0f * std::atan(std::tan(hfov * 0.5f) / aspect);
    const float sx = s.bmax[0] - s.bmin[0], sy = s.bmax[1] - s.bmin[1], sz = s.bmax[2] - s.bmin[2];
    const float radius = 0.5f * std::sqrt(sx * sx + sz * sz);
    const float fit_d = std::max(radius / std::tan(hfov * 0.5f), (0.5f * sy + 0.35f * radius) / std::tan(vfov * 0.5f));
    const float dist = std::max(0.5f, fit_d * 1.05f * s.dist);
    const render::Vec3 target{0.5f * (s.bmin[0] + s.bmax[0]), 0.45f * sy + s.bmin[1], 0.5f * (s.bmin[2] + s.bmax[2])};
    const float yaw = s.yaw * d2r;
    const render::Vec3 eye = target + render::Vec3{std::sin(yaw) * std::cos(elev), std::sin(elev),
                                                   std::cos(yaw) * std::cos(elev)} * dist;
    const render::Mat4 view = render::look_at(eye, target, {0, 1, 0});
    const render::Mat4 proj = render::perspective(vfov, aspect, 0.1f, 1000.0f);
    const float fade = std::clamp(float(s.frames - 5) / 40.0f, 0.0f, 1.0f);
    if (fade <= 0) return false;
    if (!s.view) s.view = std::make_unique<render::View3D>(*app.gpu());
    if (!s.mirror) s.mirror = std::make_unique<render::View3D>(*app.gpu());
    SDL_Renderer* r = app.renderer();
    // The floor reflection: the car mirrored about the floor (a rotation, so faces keep their
    // winding), faint, drawn first.
    {
        render::DrawOptions o = s.cam.valid ? render::showroom_options(s.cam, view, true, s.env) : render::DrawOptions{};
        o.clear[0] = o.clear[1] = o.clear[2] = o.clear[3] = 0;
        o.composite_alpha = 0.3f * fade;
        render::DrawItem it{s.model.get(), render::scale({-1, -1, 1}), 0};
        s.mirror->draw(r, dst, view, proj, eye, {it}, o);
        SDL_FlushRenderer(r);
    }
    render::DrawOptions o = s.cam.valid ? render::showroom_options(s.cam, view, false, s.env) : render::DrawOptions{};
    o.clear[0] = o.clear[1] = o.clear[2] = o.clear[3] = 0;
    o.composite_alpha = fade;
    s.view->draw(r, dst, view, proj, eye, {{s.model.get(), {}, 0}}, o);
    SDL_FlushRenderer(r);
    return true;
}

std::string car_icon_name(const PickerCar& c) {
    if (c.arcade.empty()) return c.label;
    game::GtData::ArcadeCar a;
    a.label = c.arcade;
    return a.image();
}

void add_disc_cars(App& app, const data::CarDatabase& db, const text::JisTable& jis, std::vector<PickerCar>& cars) {
    const size_t first = cars.size();
    for (const data::Car& c : db.cars()) {
        std::string model = db.model_of(c);
        if (model.empty() || !app.vfs()->exists("cars/day/" + model)) continue; // as the race screen lists them
        PickerCar e{c.label, text::game_text_for_ui(c.latin_name.empty() ? c.label : c.latin_name, &jis), model, -1,
                    db.mod_car(c.label) != nullptr, text::game_text_for_ui(c.maker, &jis), 0, {}, {}, 0, {}};
        if (e.mod) e.name += " (mod)";
        cars.push_back(e);
    }
    std::sort(cars.begin() + ptrdiff_t(first), cars.end(), [](const PickerCar& a, const PickerCar& b) { return a.name < b.name; });
}

void add_arcade_cars(App& app, const data::CarDatabase& db, const game::GtData& gd, std::vector<PickerCar>& cars) {
    const auto jis = disc_characters(*app.vfs());
    for (int k = 1; k <= game::kArcadeClasses; ++k) {
        auto list = gd.arcade_classes.find(game::arcade_class_tag(k));
        if (list == gd.arcade_classes.end()) continue;
        for (const game::GtData::ArcadeCar& a : list->second) {
            game::OnlineCar oc = game::online_car_from_arcade(db, a.label, 0);
            const data::Car* c = oc.car.empty() ? nullptr : db.car(oc.car);
            if (!c) continue; // labels this region lacks
            std::string model = db.model_of(*c);
            if (model.empty() || !app.vfs()->exists("cars/day/" + model)) continue;
            cars.push_back(PickerCar{c->label, text::game_text_for_ui(c->latin_name.empty() ? c->label : c->latin_name, &jis),
                                     model, -1, db.mod_car(c->label) != nullptr, text::game_text_for_ui(c->maker, &jis),
                                     0, {}, a.label, k, {}});
        }
    }
}

void assign_car_classes(std::vector<PickerCar>& cars, bool dirt, const std::function<const game::CarFacts&(int)>& facts) {
    std::set<std::string> arcade_bases;
    for (const PickerCar& e : cars)
        if (!e.arcade.empty()) arcade_bases.insert(e.label);
    for (size_t i = 0; i < cars.size(); ++i) {
        PickerCar& e = cars[i];
        const game::CarFacts& f = facts(int(i));
        const bool as_arcade = e.arcade.empty() && e.garage < 0 && !f.arcade_class && arcade_bases.count(e.label);
        e.arcade_class = as_arcade ? 0 : game::car_class(f, dirt);
        e.class_text = game::car_class_text(f, dirt);
    }
}

// --- GT3's side of the pages ---

namespace {

std::vector<PaintInfo> paints_of(App& app, const data::CarDatabase* db, const PickerCar& c) {
    std::vector<PaintInfo> out;
    const game::GtData* gd = nullptr;
    if (game::GtModeSession* gs = game::gt_mode_session()) gd = &gs->gt().data();
    auto info = [&](u32 id) {
        PaintInfo p;
        p.rgb = gd ? gd->color_rgb(id) : 0x808080;
        std::string n = gd ? ascii(gd->color_name_latin(id)) : "";
        if (!n.empty() && n[0] != '-') p.name = n; // names starting with '-' show nothing (menus §9.5)
        return p;
    };
    if (gd) {
        if (c.garage >= 0) {
            u32 id = gd->color_id(c.label, c.paint);
            if (id != 0xFFFFFFFFu) out.push_back(info(id));
        } else {
            int n = gd->color_count(c.label);
            for (int i = 0; i < n; ++i) out.push_back(info(gd->color_id(c.label, i)));
        }
    } else if (const data::ModCar* m = db ? db->mod_car(c.label) : nullptr; m && !m->paints.empty()) {
        // A mod car's own paints ([paints]), as the race draws them (race::CarColors::add_mod_cars).
        auto byte = [](float v) { return u32(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
        for (size_t i = 0; i < m->paints.size(); ++i)
            if (c.garage < 0 || int(i) == c.paint) {
                const std::array<float, 3>& v = m->paints[i].second;
                out.push_back({byte(v[0]) | byte(v[1]) << 8 | byte(v[2]) << 16, ""});
            }
    } else if (app.vfs()) {
        static race::CarColors colors; // the disc's paint table, when GT Mode data is not loaded
        static bool loaded = colors.load(*app.vfs());
        if (loaded)
            if (const std::vector<u32>* ids = colors.ids(c.model)) {
                if (c.garage >= 0) {
                    if (c.paint >= 0 && size_t(c.paint) < ids->size()) out.push_back({colors.rgb((*ids)[size_t(c.paint)]), ""});
                } else {
                    for (u32 id : *ids) out.push_back({colors.rgb(id), ""});
                }
            }
    }
    if (out.empty()) out.push_back({0x808080, ""});
    // The model's custom colours after the disc's (race/custom_paints.h): paint index disc count + k.
    if (c.garage < 0) {
        std::shared_ptr<const race::CustomPaints> custom = race::custom_paints();
        const std::string key = db ? race::paint_key(*db, c.label, c.model) : c.model; // (a mod car's own list)
        if (custom->disc_count(key) == int(out.size()))
            for (const race::CustomPaint& p : custom->of(key))
                if (p.listed()) out.push_back({p.rgb, p.name});
    }
    if (out.size() == 1 && out.front().name.empty())
        out.front().name = c.garage >= 0 ? "Garage paint" : "Fixed finish";
    return out;
}

struct Gt3Side : PickerSide {
    App* app = nullptr;
    PickerArt* art = nullptr;
    const data::CarDatabase* db = nullptr;
    CarTurntable turntable;
    std::function<bool(const PickerCar&)> is_favorite;
    std::function<void(const PickerCar&, bool)> set_favorite_to;

    SDL_Renderer* renderer() override { return app->renderer(); }
    const MenuInput& menu() override { return app->menu(); }
    void sound(const char* name) override { picker_sound(*app, name); }
    std::vector<PaintInfo> paints(const PickerCar& c) override { return paints_of(*app, db, c); }
    bool car_icon(const PickerCar& c, const SDL_FRect& dst, float alpha, float bright) override {
        return art->car_icon(*app, car_icon_name(c), dst, alpha, bright) || art->car_icon(*app, c.label, dst, alpha, bright);
    }
    bool draw_car(Ui&, const SDL_FRect& dst, const PickerCar& c, int paint) override {
        return turntable.draw(*app, dst, *db, c, paint, *art);
    }
    std::vector<std::pair<std::string, std::string>> specs(const PickerCar& c) override {
        std::vector<std::pair<std::string, std::string>> out;
        const data::Car* dc = db->car(c.label);
        if (!dc) return out;
        auto spec = [&](const char* label, const std::string& value) { out.emplace_back(label, value); };
        data::CarDatabase::Summary sm = db->summarize(*dc);
        char buf[64];
        std::string category = c.arcade.empty() ? c.class_text : std::string(game::arcade_class_name(c.arcade_class)) + ", arcade car";
        if (category.starts_with("Class ")) category.erase(0, 6);
        spec("Class", category);
        if (sm.year) spec("Year", std::to_string(sm.year));
        spec("Drive", ascii(sm.drive));
        // Power as the game's menus show it: a garage car's computed peak (parts and
        // condition), else the catalogue figure; truncated, in the language's unit.
        game::GtModeSession* gs = game::gt_mode_session();
        const Units units = gs ? gs->gt().data().units : language_units(app->vfs() ? app->vfs()->language() : Language::US);
        const std::string unit = std::string(" ") + game::power_unit(units);
        const auto rpm = [](const auto& text) {
            const std::string s = ascii(text);
            return s.find_first_of("0123456789") == std::string::npos ? std::string() : " / " + s;
        };
        if (c.garage >= 0 && gs && c.garage < int(gs->gt().state().garage.size())) {
            game::PowerPeak p = gs->gt().power_peak(gs->gt().state().garage[size_t(c.garage)]);
            spec("Power", std::to_string(game::display_power(p.ps, units)) + unit + " / " + std::to_string(p.rpm) + "rpm");
        } else if (sm.power_ps) {
            spec("Power", std::to_string(game::display_power(float(sm.power_ps), units)) + unit +
                              rpm(sm.power_rpm));
        }
        if (sm.torque_kgfm > 0) {
            std::snprintf(buf, sizeof buf, "%.1f kgfm", double(sm.torque_kgfm));
            spec("Torque", buf + rpm(sm.torque_rpm));
        }
        if (sm.weight_kg) spec("Weight", std::to_string(sm.weight_kg) + " kg");
        if (c.garage >= 0) spec("Setup", "garage parts and settings");
        else if (c.mod) spec("Mod car", "others are offered it");
        return out;
    }
    bool maker_logo(const std::string& maker, const SDL_FRect& dst, float alpha) override { return art->maker_logo(*app, maker, dst, alpha); }
    int maker_region(const std::string& maker) override { return art->maker_region(*app, maker); }
    bool region_flag(int region, const SDL_FRect& dst, float alpha) override { return art->region_flag(*app, region, dst, alpha); }
    bool favorite(const PickerCar& c) override { return is_favorite && is_favorite(c); }
    bool can_change_favorites() const override { return bool(set_favorite_to); }
    void set_favorite(const PickerCar& c, bool on) override {
        if (set_favorite_to) set_favorite_to(c, on);
    }
    int classes() const override { return game::kArcadeClasses; }
    std::string class_name(int k) const override { return game::arcade_class_name(k); }
    bool class_logo(int cls, const SDL_FRect& dst, float alpha) override { return art->class_logo(*app, cls, dst, alpha); }
    bool course_icon(const std::string& c, const SDL_FRect& dst, float alpha) override { return art->course_icon(*app, c, dst, alpha); }
    bool course_map(const std::string& c, const SDL_FRect& dst, float alpha) override { return art->course_map(*app, c, dst, alpha); }
    bool course_logo(const std::string& c, const SDL_FRect& dst, float alpha) override { return art->course_logo(*app, c, dst, alpha); }
    bool course_still(const std::string& c, const SDL_FRect& dst, bool cover, float alpha) override {
        return art->course_still(*app, c, dst, cover, alpha);
    }
};

} // namespace

struct CarPicker::Side : Gt3Side {};
struct CoursePicker::Side : Gt3Side {};

CarPicker::CarPicker() : side_(std::make_unique<Side>()) {}
CarPicker::~CarPicker() = default;

void CarPicker::open(App& app, PickerArt& art, const data::CarDatabase& db, const std::vector<PickerCar>& cars, int selected,
                     int paint, std::function<std::string(int, int)> note, std::function<bool(int)> allowed, CarPages::Entry entry) {
    side_->app = &app, side_->art = &art, side_->db = &db;
    pages_.open(*side_, cars, selected, paint, std::move(note), std::move(allowed), entry);
}
void CarPicker::set_database(const data::CarDatabase& db) { side_->db = &db; }
void CarPicker::set_favorites(std::function<bool(const PickerCar&)> is, std::function<void(const PickerCar&, bool)> set) {
    side_->is_favorite = std::move(is), side_->set_favorite_to = std::move(set);
}
PickerSide& CarPicker::side(App& app, PickerArt& art) {
    side_->app = &app, side_->art = &art;
    return *side_;
}
CarPicker::Result CarPicker::update(App& app) {
    side_->app = &app;
    return pages_.update();
}
void CarPicker::render(App& app, Ui& ui) {
    side_->app = &app;
    pages_.render(ui);
}
void CarPicker::refresh(App& app) {
    side_->app = &app;
    pages_.refresh();
}
std::vector<PaintInfo> CarPicker::paints(App& app, const PickerCar& c) const { return paints_of(app, side_->db, c); }

CoursePicker::CoursePicker() : side_(std::make_unique<Side>()) {}
CoursePicker::~CoursePicker() = default;

void CoursePicker::open(const std::vector<PickerCourse>& courses, int selected, std::function<u32(const std::string&)> length_m) {
    pages_.open(*side_, courses, selected, std::move(length_m));
}
CoursePicker::Result CoursePicker::update(App& app) {
    side_->app = &app;
    return pages_.update();
}
void CoursePicker::render(App& app, Ui& ui, PickerArt& art) {
    side_->app = &app, side_->art = &art;
    pages_.render(ui);
}

} // namespace gt3r
