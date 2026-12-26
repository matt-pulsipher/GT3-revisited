// Reusable 3D model viewer (see screen_model_viewer.h) and the `viewer`
// demo screen with procedural test models.

#include "app/screen_model_viewer.h"

#include "app/app.h"
#include "app/menu_tools.h"
#include "app/menu_search.h"
#include "app/screen_registry.h"
#include "base/file.h"
#include "base/log.h"
#include "formats/model/gltf_export.h"
#include "render/test_models.h"
#include "render/view3d.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <optional>

namespace gt3r {

namespace {

const char* wire_name(render::WireMode m) {
    switch (m) {
    case render::WireMode::Off: return "solid";
    case render::WireMode::Overlay: return "solid+wire";
    default: return "wire";
    }
}

const char* cull_name(const std::optional<render::CullMode>& c) {
    if (!c) return "material";
    switch (*c) {
    case render::CullMode::None: return "none";
    case render::CullMode::Back: return "back";
    default: return "front";
    }
}

class ModelViewerScreen : public Screen {
public:
    ModelViewerScreen(std::string title, std::vector<std::string> items, ModelLoader load, ModelExport exports)
        : title_(std::move(title)), items_(std::move(items)), load_(std::move(load)), exports_(std::move(exports)) {
        if (exports_.folder.empty()) exports_.folder = file_name(title_);
        apply_debug_state();
        filter();
    }

    ~ModelViewerScreen() override {
        model_.reset();
        grid_.reset();
        view_.reset();
    }

    bool landscape_ui() const override { return !clean_; }
    bool menu_input_any_device() const override { return true; }
    TouchLayout touch_layout() const override { return TouchLayout::None; }
    bool clickable(float x, float y) const override {
        if (search_.active()) return search_.clickable(x, y);
        return tools_.at(x, y) || (!fullscreen_ && index_.list.at(x, y) >= 0);
    }
    void cancel_contact() override { pointer_.clear(); index_.list.cancel(); }

    void update(App& app, double dt) override {
        const MenuInput& m = app.menu();
        const auto actions = pointer_.take();
        if (search_.active()) {
            if (search_.update(m, actions, index_.query)) filter();
            return;
        }
        // The right button pans the model.
        const int tool = tools_.clicked(actions, 0);
        const int n = index_.size();
        PadState pad = app.input().pad(0);
        const bool back = tool == Back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
        const bool was_full = fullscreen_;
        if (!fullscreen_) {
            if (back) return app.pop();
            if (tool == Clear) {
                index_.query.clear();
                filter();
                return;
            }
            if (tool == Find || search_.requested(m)) {
                cancel_contact();
                search_.open(app.window(), "Find a model", index_.query);
                return;
            }
            const int hit = index_.list.update(m, actions, dt, n, 0);
            const bool enlarge = n && (tool == Expand || m.pressed(PadButton::Cross) ||
                                      (hit >= 0 && index_.current() == sel_ && loaded_ == sel_));
            if (n && index_.current() != sel_) sel_ = index_.current(), settle_ = 0;
            if (n && (enlarge || hit >= 0) && loaded_ != sel_) load(app, sel_);
            if (enlarge) fullscreen_ = true;
            // The list owns the d-pad and left stick; only zoom reaches the camera.
            pad.buttons = u16(pad.buttons & ~((1u << unsigned(PadButton::Up)) | (1u << unsigned(PadButton::Down)) |
                                              (1u << unsigned(PadButton::Left)) | (1u << unsigned(PadButton::Right))));
            pad.axes[size_t(PadAxis::LX)] = pad.axes[size_t(PadAxis::LY)] = 128;
        } else if (back) {
            fullscreen_ = false;
            index_.focus(sel_);
        }
        if (tool == Spin || (was_full && m.pressed(PadButton::Cross) && !back))
            camera_.turntable = !camera_.turntable;
        // Load the highlighted item once the selection has settled.
        settle_ += dt;
        if (n > 0 && loaded_ != sel_ && settle_ > 0.25) load(app, sel_);

        if (tool == Info) stats_on_ = !stats_on_;
        if (tool == Wire || m.pressed(PadButton::Square)) options_.wire = render::WireMode((int(options_.wire) + 1) % 3);
        if (tool == Detail || m.pressed(PadButton::Select)) {
            options_.lod = options_.lod >= max_lod_ ? -1 : options_.lod + 1;
            update_stats();
        }
        if (tool == Cull || m.pressed(PadButton::Start)) {
            if (!options_.cull) options_.cull = render::CullMode::None;
            else if (*options_.cull == render::CullMode::None) options_.cull = render::CullMode::Back;
            else if (*options_.cull == render::CullMode::Back) options_.cull = render::CullMode::Front;
            else options_.cull.reset();
        }
        if (tool == Grid || m.pressed(PadButton::L3)) show_grid_ = !show_grid_;
        if ((tool == Export || m.pressed(PadButton::R2) || (debug_export_ && loaded_ >= 0)) && n > 0) {
            debug_export_ = false;
            save_glb(app, sel_);
        }
        if (notice_time_ > 0) notice_time_ -= dt;
        camera_.update(pad, dt);
    }

    void on_event(App&, const SDL_Event& e) override {
        pointer_.event(e, true);
        if (!fullscreen_) search_.event(e);
        if (!search_.active() && menu_view_event(view_box_, e)) camera_.handle_event(e);
    }

    void render(App& app, Ui& ui) override {
        if (clean_) { // only the model, over the whole window (cut-out renders)
            if (app.gpu() && !view_) view_ = std::make_unique<render::View3D>(*app.gpu());
            if (view_ && model_) {
                std::vector<render::DrawItem> draw{{model_.get(), {}, -2}};
                view_->draw(ui.renderer(), {0, 0, float(Ui::kWidth), float(Ui::kHeight)}, camera_, draw, options_);
            }
            return;
        }
        const auto& p = ui.palette();
        const UiRect body = menu_body(ui);
        if (fullscreen_)
            tools_.header(ui, title_, "", Back, {{Spin, "Spin", camera_.turntable}, {Info, "Stats", stats_on_}, {Export, "Export"}});
        else {
            const bool filtered = !index_.query.empty();
            tools_.header(ui, title_, "", Back, {{filtered ? Clear : Find, filtered ? "Clear" : "Find"},
                          {Spin, "Spin", camera_.turntable}, {Info, "Stats", stats_on_}, {Export, "Export"}, {Expand, "View"}});
        }
        view_box_ = body;
        if (!fullscreen_) {
            const float w = std::floor(body.w * 0.34f);
            const UiRect pane{body.x, body.y, w, body.h};
            index_.list.draw(ui, pane, index_.size(), [&](int i, UiRect box, bool selected, bool held) {
                menu_row(ui, box, items_[size_t(index_.row(i))], "", selected, false, true, held);
            });
            if (!index_.size()) menu_note(ui, pane, "No models found");
            view_box_.x += w + 4, view_box_.w -= w + 4;
        }
        const float h = ui.touch() ? 46 : 38;
        view_box_.h -= h;
        const std::string lod = "LOD  " + (options_.lod < 0 ? std::string("all") : std::to_string(options_.lod));
        tools_.draw(ui, {view_box_.x, view_box_.bottom(), view_box_.w, h},
                    {{Wire, wire_name(options_.wire)}, {Detail, lod},
                     {Cull, std::string("Cull  ") + cull_name(options_.cull)}, {Grid, "Grid", show_grid_}});
        const SDL_FRect vr{view_box_.x, view_box_.y, view_box_.w, view_box_.h};
        if (app.gpu() && !view_) view_ = std::make_unique<render::View3D>(*app.gpu());
        if (view_ && model_ && index_.size()) {
            std::vector<render::DrawItem> draw{{model_.get(), {}, -2}};
            if (show_grid_ && grid_) draw.push_back({grid_.get(), {}, -1, true});
            view_->draw(ui.renderer(), vr, camera_, draw, options_);
        } else {
            ui.fill(vr.x, vr.y, vr.w, vr.h, p.dark);
            if (error_.empty()) ui.label(inset(view_box_, 12), !index_.size() ? "No selection" :
                !app.gpu() ? "3D renderer unavailable" : "Loading...", 16, p.muted, 0.5f);
        }
        if (!error_.empty() || notice_time_ > 0)
            menu_note(ui, {vr.x, vr.y, vr.w, 32}, notice_time_ > 0 ? notice_ : error_, notice_time_ <= 0 || notice_bad_);
        if (stats_on_ && loaded_ >= 0 && index_.size()) draw_stats(app, ui, vr);
        menu_footer(ui, fullscreen_ ? "Stick  Orbit    {L1}/{R1} Zoom   {Cross} Spin   {Square} Wire   {Select} LOD   {Start} Cull   {Triangle} Back"
                                   : "{Cross} View   {Square} Wire   {L1}/{R1} Zoom   {R2} Export   {Triangle} Back");
        search_.draw(ui);
    }

private:
    enum { Back = 1, Find, Clear, Expand, Spin, Info, Wire, Detail, Grid, Cull, Export };
    UiRect view_box_{};
    MenuTools tools_;
    MenuSearch search_;
    MenuIndex index_;
    PointerInput pointer_;
    bool stats_on_ = false;
    void filter() {
        index_.filter(int(items_.size()), sel_, [&](int i) -> const auto& { return items_[size_t(i)]; });
        if (index_.size()) sel_ = index_.current();
    }

    // GT3R_VIEWER="item=2,wire=1,lod=-1,cull=0,full=1,yaw=0.5,pitch=0.3,zoom=0.8,spin=0" presets the
    // viewer state, so `--shot` screenshots can show any configuration. find=<text> selects the
    // first item containing it; clean=1 draws only the model over the whole window on a flat
    // magenta (key=1) or the clear colour, for cut-out renders (mod pictures). export=1 saves the
    // first item loaded as R2 does.
    void apply_debug_state() {
        const char* env = SDL_getenv("GT3R_VIEWER");
        if (!env) return;
        std::string s = env;
        size_t pos = 0;
        while (pos < s.size()) {
            size_t end = s.find(',', pos);
            if (end == std::string::npos) end = s.size();
            std::string kv = s.substr(pos, end - pos);
            pos = end + 1;
            size_t eq = kv.find('=');
            if (eq == std::string::npos) continue;
            std::string k = kv.substr(0, eq);
            float v = std::strtof(kv.c_str() + eq + 1, nullptr);
            if (k == "find") {
                std::string want = kv.substr(eq + 1);
                for (size_t i = 0; i < items_.size(); ++i)
                    if (items_[i].find(want) != std::string::npos) {
                        sel_ = int(i);
                        break;
                    }
            } else if (k == "clean") clean_ = v != 0, fullscreen_ = fullscreen_ || clean_;
            else if (k == "key" && v != 0) {
                options_.clear[0] = 1, options_.clear[1] = 0, options_.clear[2] = 1, options_.clear[3] = 1;
            } else if (k == "item") sel_ = std::clamp(int(v), 0, std::max(0, int(items_.size()) - 1));
            else if (k == "wire") options_.wire = render::WireMode(std::clamp(int(v), 0, 2));
            else if (k == "lod") debug_lod_ = int(v);
            else if (k == "cull") options_.cull = render::CullMode(std::clamp(int(v), 0, 2));
            else if (k == "full") fullscreen_ = v != 0;
            else if (k == "yaw") debug_yaw_ = v;
            else if (k == "pitch") debug_pitch_ = v;
            else if (k == "zoom") debug_zoom_ = v;
            else if (k == "spin") camera_.turntable = v != 0;
            else if (k == "grid") show_grid_ = v != 0;
            else if (k == "export") debug_export_ = v != 0;
        }
    }

    void draw_stats(App& app, Ui& ui, const SDL_FRect& vr) {
        char line[160];
        std::snprintf(line, sizeof(line), "meshes %zu  verts %zu  tris %zu  tex %zu", stats_.meshes, stats_.vertices,
                      stats_.triangles, stats_.textures);
        const float y = vr.y + vr.h - 46;
        ui.fill(vr.x, y, vr.w, 46, Color{10, 11, 14, 191});
        ui.label({vr.x + 8, y, vr.w - 16, 23}, line, 15, ui.palette().ink);
        char lod[16];
        if (options_.lod < 0) std::snprintf(lod, sizeof(lod), "all");
        else std::snprintf(lod, sizeof(lod), "%d/%d", options_.lod, max_lod_);
        if (view_)
            std::snprintf(line, sizeof(line), "LOD %s  %s  cull %s  %s %dxAA %dx%d", lod, wire_name(options_.wire),
                          cull_name(options_.cull), app.gpu()->driver_name(), app.gpu()->msaa(), view_->pixel_width(),
                          view_->pixel_height());
        else
            std::snprintf(line, sizeof(line), "LOD %s  %s  cull %s", lod, wire_name(options_.wire), cull_name(options_.cull));
        ui.label({vr.x + 8, y + 21, vr.w - 16, 23}, line, 14, ui.palette().muted);
    }

    // A file name from an item's label: its first word ("<id>  <name>" in the car viewer).
    static std::string file_name(const std::string& label) {
        std::string out;
        for (char c : label.substr(0, label.find("  "))) {
            const bool keep = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
            out += keep ? char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c) : '_';
        }
        return out.empty() ? std::string("model") : out.substr(0, 64);
    }

    void save_glb(App& app, int index) {
        notice_time_ = 6;
        notice_bad_ = true;
        try {
            scene::Model model = (exports_.load ? exports_.load : load_)(app, size_t(index));
            GlbExportOptions o;
            o.lod = options_.lod;
            o.passes = exports_.passes;
            const Bytes glb = export_glb(model, o);
            const std::string rel = "exports/" + exports_.folder + "/" + file_name(items_[size_t(index)]) +
                                    (o.lod > 0 ? "_lod" + std::to_string(o.lod) : "") + ".glb";
            const std::string path = app.data_dir() + rel;
            if (!host_make_dir(app.data_dir() + "exports/" + exports_.folder) || !write_host_file(path, glb)) {
                notice_ = "Could not save " + path;
                LOG_WARN("Viewer: %s", notice_.c_str());
                return;
            }
            notice_ = "Saved " + rel;
            notice_bad_ = false;
            LOG_INFO("Viewer: saved %s (%zu bytes)", path.c_str(), glb.size());
        } catch (const std::exception& e) {
            notice_ = std::string("Could not export: ") + e.what();
            LOG_WARN("Viewer: %s", notice_.c_str());
        }
    }

    void update_stats() {
        size_t i = size_t(options_.lod + 1);
        stats_ = i < lod_stats_.size() ? lod_stats_[i] : render::ModelStats{};
    }

    void load(App& app, int index) {
        loaded_ = index;
        settle_ = 0;
        error_.clear();
        model_.reset();
        grid_.reset();
        stats_ = {};
        lod_stats_.clear();
        try {
            scene::Model model = load_(app, size_t(index));
            if (model.bounds_min[0] == 0 && model.bounds_max[0] == 0 && model.bounds_min[1] == 0 &&
                model.bounds_max[1] == 0)
                model.compute_bounds();
            lod_stats_.clear();
            lod_stats_.push_back(render::model_stats(model, -1));
            max_lod_ = lod_stats_[0].max_lod;
            for (int l = 0; l <= max_lod_; ++l) lod_stats_.push_back(render::model_stats(model, l));
            if (options_.lod > max_lod_) options_.lod = 0;
            camera_.frame(model.bounds_min, model.bounds_max);
            if (debug_lod_ != -2) options_.lod = std::min(debug_lod_, max_lod_);
            if (debug_yaw_) camera_.yaw = *debug_yaw_;
            if (debug_pitch_) camera_.pitch = *debug_pitch_;
            if (debug_zoom_) camera_.distance *= *debug_zoom_;
            update_stats();
            if (app.gpu()) {
                model_ = std::make_unique<render::GpuModel>(*app.gpu(), model, false, true);
                scene::Model grid = render::make_ground_grid(model.bounds_min, model.bounds_max);
                grid_ = std::make_unique<render::GpuModel>(*app.gpu(), grid);
            }
            LOG_INFO("Viewer: loaded '%s' (%zu meshes, %zu vertices, %zu triangles, %zu textures)",
                     items_[size_t(index)].c_str(), stats_.meshes, stats_.vertices, stats_.triangles, stats_.textures);
        } catch (const std::exception& e) {
            error_ = e.what();
            LOG_WARN("Viewer: could not load '%s': %s", items_[size_t(index)].c_str(), e.what());
        }
    }

    std::string title_;
    std::vector<std::string> items_;
    ModelLoader load_;
    ModelExport exports_;
    std::string notice_; // the last export's result, shown for notice_time_ seconds
    double notice_time_ = 0;
    bool notice_bad_ = false;
    int sel_ = 0, loaded_ = -1, max_lod_ = 0;
    double settle_ = 1.0; // load the first item immediately
    bool fullscreen_ = false, show_grid_ = true, clean_ = false;
    std::string error_;
    int debug_lod_ = -2;
    bool debug_export_ = false;
    std::optional<float> debug_yaw_, debug_pitch_, debug_zoom_;
    render::ModelStats stats_;
    std::vector<render::ModelStats> lod_stats_; // [0] = all LODs, [1 + n] = LOD n
    render::OrbitCamera camera_;
    render::DrawOptions options_;
    std::unique_ptr<render::View3D> view_;
    std::unique_ptr<render::GpuModel> model_, grid_;
};

} // namespace

std::unique_ptr<Screen> make_model_viewer(std::string title, std::vector<std::string> items, ModelLoader load,
                                          ModelExport exports) {
    return std::make_unique<ModelViewerScreen>(std::move(title), std::move(items), std::move(load), std::move(exports));
}

GT3R_REGISTER_SCREEN_NO_DISC(model_viewer_demo, "viewer", "3D viewer (test scene)",
                     "Renderer test: procedural models, materials, orbit camera, wireframe.", 90, [] {
                         std::vector<std::string> names;
                         for (int i = 0; i < render::kTestModelVariants; ++i) names.push_back(render::test_model_name(i));
                         return make_model_viewer("Test scene", std::move(names),
                                                  [](App&, size_t i) { return render::make_test_model(int(i)); });
                     });

} // namespace gt3r
