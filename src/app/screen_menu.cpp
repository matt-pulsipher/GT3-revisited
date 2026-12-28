// Menu viewer: composes original menu pages (.pmb) statically, and browses
// IMGS image sets. First consumer of src/formats/menu and src/menu.
//
// For automated screenshots, GT3R_MENU="<vol path>[:page[:focus]]" opens a
// file directly, e.g. GT3R_MENU=menu/US/gt_mode2.pmb:0 gt3r --screen menu --shot x.png

#include "app/app.h"
#include "app/menu_tools.h"
#include "app/screen_registry.h"
#include "base/log.h"
#include "formats/menu/imgs.h"
#include "menu/menu_renderer.h"
#include "menu/menu_scene.h"
#include "menu/menu_text.h"
#include "text/game_font.h"

#include <algorithm>
#include <cstdlib>

namespace gt3r {

namespace {

using namespace gt3r::menu;

bool ends_with(const std::string& s, std::string_view suf) {
    return s.size() >= suf.size() && s.compare(s.size() - suf.size(), suf.size(), suf) == 0;
}

class MenuScreen : public Screen {
public:
    ~MenuScreen() override { clear_view(); }

    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool clickable(float x, float y) const override {
        if (tools_.at(x, y)) return true;
        if (!viewing_) return files_list_.at(x, y) >= 0;
        return imgs_ ? imgs_grid_ && grid_.at(x, y) >= 0 : layer_list_.at(x, y) >= 0;
    }
    void cancel_contact() override { pointer_.clear(); files_list_.cancel(); layer_list_.cancel(); grid_.stop(); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }

    void update(App& app, double dt) override {
        if (!renderer_) {
            renderer_ = std::make_unique<MenuRenderer>(app.renderer());
            if (fonts_.load(*app.vfs(), app.renderer())) renderer_->set_text_drawer(make_game_font_drawer(fonts_));
        }
        if (files_dirty_) refresh(app);
        if (const char* env = std::getenv("GT3R_MENU"); env && !env_done_) {
            env_done_ = true;
            open_from_env(app, env);
        }
        const MenuInput& m = app.menu();
        const auto actions = pointer_.take();
        const int tool = tools_.clicked(actions, Back);
        if (viewing_) return update_view(m, actions, tool);
        if (tool == Back || m.pressed(PadButton::Triangle)) return app.pop();
        const int n = int(files_.size());
        const int dl = tool == Previous || m.pressed(PadButton::L1) ? -1 : tool == Next || m.pressed(PadButton::R1) ? 1 : 0;
        if (dl) {
            int count = 0;
            while (kMenuLanguages[count]) ++count;
            lang_ = (lang_ + dl + count) % count;
            files_dirty_ = true;
            return;
        }
        const int page = m.pressed(PadButton::L2) ? -25 : m.pressed(PadButton::R2) ? 25 : 0;
        if (page && n) files_list_.focus(std::clamp(files_list_.selected + page, 0, n - 1));
        if (const int i = files_list_.update(m, actions, dt, n, 0); i >= 0) open(app, files_[size_t(i)]);
    }

    void render(App& app, Ui& ui) override {
        if (viewing_) return render_view(app, ui);
        tools_.header(ui, "Menu viewer", std::to_string(files_.size()) + " files", Back,
                      {{Previous, "<"}, {0, kMenuLanguages[lang_], false, 54}, {Next, ">"}});
        UiRect body = menu_body(ui);
        if (!error_.empty()) body = menu_message(ui, body, error_, true);
        files_list_.draw(ui, body, int(files_.size()), [&](int i, UiRect box, bool selected, bool held) {
            const auto& file = files_[size_t(i)];
            menu_row(ui, box, file, ends_with(file, ".imgs") ? "Images" : "Layout", selected, false, true, held);
        });
        if (files_.empty()) menu_note(ui, body, "No menu files");
        menu_footer(ui, "{Cross} Open   {L1}/{R1} Language   {L2}/{R2} Page   {Triangle} Back");
    }

private:
    enum { Back = 1, Previous, Next, FocusUp, FocusDown, Font, Labels, Outlines, Aspect, Grid };
    MenuTools tools_;
    MenuList files_list_, layer_list_;
    MenuScroll grid_;
    PointerInput pointer_;
    float cell_ = 1;
    bool reveal_ = true;

    void refresh(App& app) {
        files_dirty_ = false;
        files_.clear();
        std::string lang = kMenuLanguages[lang_];
        for (auto& f : list_menu_files(*app.vfs(), lang, ".pmb")) files_.push_back(f);
        for (auto& f : list_menu_files(*app.vfs(), lang, ".imgs")) files_.push_back(f);
        for (auto& f : list_menu_files(*app.vfs(), "", ".imgs")) files_.push_back(f);
        for (const std::string& name : app.vfs()->list_dir("race/" + lang + "/"))
            if (ends_with(name, ".imgs")) files_.push_back("race/" + lang + "/" + name);
        for (const std::string& name : app.vfs()->list_dir("race/"))
            if (ends_with(name, ".imgs")) files_.push_back("race/" + name);
        files_list_.reset(std::clamp(files_list_.selected, 0, std::max(0, int(files_.size()) - 1)));
    }

    void open_from_env(App& app, std::string spec) {
        std::vector<std::string> parts;
        size_t start = 0;
        for (;;) {
            size_t c = spec.find(':', start);
            parts.push_back(spec.substr(start, c == std::string::npos ? c : c - start));
            if (c == std::string::npos) break;
            start = c + 1;
        }
        open(app, parts[0]);
        if (!viewing_) return;
        if (parts.size() > 1) {
            int p = scene_ ? scene_->file().find_page(parts[1]) : -1;
            page_ = p >= 0 ? p : std::atoi(parts[1].c_str());
            image_ = page_;
        }
        if (parts.size() > 2) focus_ = std::atoi(parts[2].c_str());
        clamp_view();
    }

    void clear_view() {
        if (renderer_) renderer_->set_scene(nullptr);
        scene_.reset();
        for (SDL_Texture* t : imgs_textures_)
            if (t) SDL_DestroyTexture(t);
        imgs_textures_.clear();
        imgs_.reset();
        if (target_) SDL_DestroyTexture(target_);
        target_ = nullptr;
        viewing_ = false;
    }

    void open(App& app, const std::string& path) {
        clear_view();
        error_.clear();
        path_ = path;
        page_ = 0;
        layer_sel_ = 0;
        layer_list_.reset();
        grid_ = {};
        reveal_ = true;
        image_ = 0;
        focus_ = -1;
        layers_.clear();
        try {
            if (ends_with(path, ".imgs")) {
                auto data = app.vfs()->read(path);
                if (!data) throw FormatError("cannot read " + path);
                imgs_ = std::make_unique<Imgs>(Imgs::parse(*data));
                for (size_t i = 0; i < imgs_->entries.size(); ++i) {
                    Tex1::Image img = imgs_->decode(*data, i);
                    SDL_Texture* t = nullptr;
                    if (img.width && img.height) {
                        t = SDL_CreateTexture(app.renderer(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
                                              int(img.width), int(img.height));
                        if (t) {
                            SDL_UpdateTexture(t, nullptr, img.rgba.data(), int(img.width * 4));
                            SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
                        }
                    }
                    imgs_textures_.push_back(t);
                }
            } else {
                scene_ = std::make_unique<MenuScene>(MenuScene::load(*app.vfs(), path));
                renderer_->set_scene(scene_.get());
                missing_images_ = scene_->image_failures() != 0;
            }
            viewing_ = true;
        } catch (const std::exception& e) {
            error_ = e.what();
            LOG_WARN("Menu viewer: %s: %s", path.c_str(), e.what());
            clear_view();
        }
    }

    int page_count() const { return scene_ ? int(scene_->file().pages.size()) : 0; }

    void clamp_view() {
        if (scene_) {
            page_ = std::clamp(page_, 0, std::max(0, page_count() - 1));
            int items = page_count() ? int(scene_->file().pages[page_].items.size()) : 0;
            focus_ = std::clamp(focus_, -1, items - 1);
        }
        if (imgs_) image_ = std::clamp(image_, 0, std::max(0, int(imgs_->entries.size()) - 1));
    }

    void update_view(const MenuInput& m, const std::vector<MenuAction>& actions, int tool) {
        if (tool == Back || m.pressed(PadButton::Triangle)) {
            cancel_contact();
            return clear_view();
        }
        const int h = tool == Previous ? -1 : tool == Next ? 1 : m.horizontal();
        if (imgs_) {
            const int n = int(imgs_->entries.size());
            if (n && (h || m.vertical())) {
                image_ = (image_ + (h + m.vertical() * 8) % n + n) % n;
                reveal_ = true;
            }
            if (tool == Grid || m.pressed(PadButton::Square)) {
                imgs_grid_ = !imgs_grid_;
                reveal_ = true;
                return;
            }
            if (!imgs_grid_) return;
            grid_.tick(m.dt());
            for (const auto& a : actions) {
                if (grid_.input(a) || a.kind != MenuAction::Kind::Click) continue;
                const int row = grid_.at(a.x, a.y);
                const int col = int((a.x - grid_.view().x) / cell_);
                const int i = row * 8 + col;
                if (row >= 0 && col >= 0 && col < 8 && i < n) image_ = i, imgs_grid_ = false;
            }
            return;
        }
        if (!scene_) return;
        int pc = page_count();
        if (pc && h) {
            page_ = (page_ + h + pc) % pc;
            focus_ = -1;
            layers_.clear();
            layer_sel_ = 0;
            layer_list_.reset();
        }
        focus_ += tool == FocusUp ? -1 : tool == FocusDown ? 1 : m.vertical();
        if (pc) {
            const Page& pg = scene_->file().pages[page_];
            int nl = int(pg.layers.size());
            if (nl) {
                if (m.pressed(PadButton::L1)) layer_sel_ = (layer_sel_ + nl - 1) % nl;
                if (m.pressed(PadButton::R1)) layer_sel_ = (layer_sel_ + 1) % nl;
                if (layer_list_.selected != layer_sel_) layer_list_.focus(layer_sel_);
                const int hit = layer_list_.update(MenuInput{}, actions, m.dt(), nl);
                if (hit >= 0) layer_sel_ = hit;
                if (hit >= 0 || m.pressed(PadButton::Square)) {
                    layers_.resize(nl, -1);
                    bool vis = scene_->layer_visible(page_, layer_sel_, options());
                    layers_[layer_sel_] = vis ? 0 : 1;
                }
            }
        }
        if (tool == Labels || m.pressed(PadButton::Circle)) render_opts_.widget_labels = !render_opts_.widget_labels;
        if (tool == Outlines || m.pressed(PadButton::Cross)) render_opts_.outlines = !render_opts_.outlines;
        if (tool == Aspect || m.pressed(PadButton::Select)) aspect43_ = !aspect43_;
        if ((tool == Font || m.pressed(PadButton::Start)) && renderer_) {
            game_font_ = !game_font_ && fonts_.loaded();
            if (game_font_) renderer_->set_text_drawer(make_game_font_drawer(fonts_));
            else renderer_->set_text_drawer(draw_text_debug_font);
        }
        clamp_view();
    }

    SceneOptions options() const {
        SceneOptions o;
        o.layer_visible = layers_;
        o.focus = focus_;
        return o;
    }

    void draw_checker(Ui& ui, const SDL_FRect& r) {
        const float cell = 8;
        for (float y = 0; y < r.h; y += cell)
            for (float x = 0; x < r.w; x += cell) {
                bool odd = (int(x / cell) + int(y / cell)) & 1;
                ui.fill(r.x + x, r.y + y, std::min(cell, r.w - x), std::min(cell, r.h - y),
                        odd ? Color{60, 60, 66} : Color{44, 44, 50});
            }
    }

    void render_view(App& app, Ui& ui) {
        if (imgs_) {
            render_imgs(ui);
            return;
        }
        const PmbFile& f = scene_->file();
        const Page* pg = f.pages.empty() ? nullptr : &f.pages[page_];
        tools_.header(ui, "Menu viewer", path_, Back,
                      {{Outlines, "Outline", render_opts_.outlines}, {Labels, "Labels", render_opts_.widget_labels},
                       {Font, "Font", game_font_}, {Aspect, "4:3", aspect43_}});
        const UiRect body = menu_body(ui);
        const float pw = std::max(body.w * 0.35f, 220.0f);
        const float row = ui.touch() ? 46 : 38;
        const std::string page = pg ? std::to_string(page_ + 1) + " / " + std::to_string(f.pages.size()) + "   " + pg->name : "No pages";
        tools_.draw(ui, {body.x, body.y, pw, row}, {{Previous, "<"}, {0, page, false, pw - 92}, {Next, ">"}});
        if (pg) {
            const SceneOptions so = options();
            const UiRect panel{body.x, body.y + row, pw, body.h - row * 2 - 24};
            layer_list_.draw(ui, panel, int(pg->layers.size()), [&](int i, UiRect r, bool selected, bool held) {
                const auto& l = pg->layers[size_t(i)];
                const bool vis = scene_->layer_visible(page_, i, so);
                const std::string name = l.name + "  (" + std::to_string(l.elements.size() + l.widgets.size()) + ")";
                menu_row(ui, r, name, vis ? "On" : "Off", selected, true, true, held);
            }, true);
            const std::string focus = focus_ >= 0 && focus_ < int(pg->items.size()) ? pg->items[size_t(focus_)].name :
                                      "Focus   /   " + std::to_string(pg->items.size()) + " items";
            tools_.draw(ui, {body.x, panel.bottom(), pw, row}, {{FocusUp, "-"}, {0, focus, false, pw - 92}, {FocusDown, "+"}});
            ui.label({body.x + 10, body.bottom() - 24, pw - 20, 24}, std::to_string(f.images.size()) + " images" +
                     (missing_images_ ? "   /   Missing images" : ""), 14, ui.palette().muted);
        }

        // Compose at native 640x448 into a texture, then show it at 4:3.
        if (!target_) {
            target_ = SDL_CreateTexture(app.renderer(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET,
                                        int(kMenuWidth), int(kMenuHeight));
            if (target_) SDL_SetTextureScaleMode(target_, SDL_SCALEMODE_LINEAR);
        }
        float ax = body.x + pw + 4, ay = body.y, aw = body.right() - ax, ah = body.h;
        float aspect = aspect43_ ? 4.0f / 3.0f : kMenuWidth / kMenuHeight;
        float w = std::min(aw, ah * aspect), h = w / aspect;
        SDL_FRect dst{ax + (aw - w) / 2, ay + (ah - h) / 2, w, h};
        if (target_ && pg) {
            SDL_Renderer* r = app.renderer();
            SDL_Texture* prev = SDL_GetRenderTarget(r);
            SDL_SetRenderTarget(r, target_);
            SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
            SDL_RenderClear(r);
            renderer_->draw(page_, options(), render_opts_, SDL_FRect{0, 0, kMenuWidth, kMenuHeight});
            SDL_SetRenderTarget(r, prev);
            SDL_RenderTexture(r, target_, nullptr, &dst);
        }
        menu_footer(ui, "{Left/Right} Page   {Up/Down} Focus   {L1}/{R1} Layer   {Square} Toggle   {Cross} Outline   {Triangle} Back");
    }

    void render_imgs(Ui& ui) {
        const int n = int(imgs_->entries.size());
        const UiRect body = menu_body(ui);
        tools_.header(ui, "Images", path_, Back,
                      {{Previous, "<"}, {0, n ? std::to_string(image_ + 1) + " / " + std::to_string(n) : "0"}, {Next, ">"},
                       {Grid, imgs_grid_ ? "View" : "Grid"}});
        char buf[160];
        if (!n) menu_note(ui, body, "No images");
        else if (imgs_grid_) {
            const float cw = cell_ = body.w / 8, ch = std::clamp(cw * 0.8f, 64.0f, 102.0f);
            grid_.layout(body, ((n + 7) / 8) * ch, ch);
            if (std::exchange(reveal_, false)) grid_.show_row(image_ / 8);
            MenuClip clip(ui, body);
            for (int idx = grid_.first() * 8; idx < std::min(n, grid_.end() * 8); ++idx) {
                const float x = body.x + (idx % 8) * cw, y = grid_.row(idx / 8).y;
                if (idx == image_) ui.selection({x, y, cw - 2, ch - 2});
                if (SDL_Texture* t = imgs_textures_[idx]) {
                    float tw, th;
                    SDL_GetTextureSize(t, &tw, &th);
                    float bw = cw - 8, bh = ch - 18;
                    float s = std::min({bw / tw, bh / th, 1.0f});
                    SDL_FRect d{x + 3 + (bw - tw * s) / 2, y + 3 + (bh - th * s) / 2, tw * s, th * s};
                    SDL_RenderTexture(ui.renderer(), t, nullptr, &d);
                }
                ui.label({x + 4, y + ch - 21, cw - 10, 19}, imgs_->entries[idx].name, 14, ui.palette().ink, 0.5f);
            }
            grid_.draw(ui);
        } else {
            SDL_Texture* t = imgs_textures_[image_];
            SDL_FRect box{body.x, body.y + 28, body.w, body.h - 28};
            if (t) {
                float tw, th;
                SDL_GetTextureSize(t, &tw, &th);
                float s = std::min({box.w / tw, box.h / th, 2.0f});
                SDL_FRect d{box.x + (box.w - tw * s) / 2, box.y + (box.h - th * s) / 2, tw * s, th * s};
                draw_checker(ui, d);
                SDL_RenderTexture(ui.renderer(), t, nullptr, &d);
                std::snprintf(buf, sizeof(buf), "%d/%d  %s  %gx%g", image_ + 1, n,
                              imgs_->entries[image_].name.c_str(), tw, th);
            } else {
                std::snprintf(buf, sizeof(buf), "%d/%d  %s  (decode failed)", image_ + 1, n,
                              imgs_->entries[image_].name.c_str());
            }
            ui.label({body.x + 8, body.y, body.w - 16, 28}, buf, 16, ui.palette().ink);
        }
        menu_footer(ui, "{Arrows} Select   {Square} Grid / single   {Triangle} Back");
    }

    text::GameFonts fonts_; // declared before renderer_: the text drawer refers to it
    bool game_font_ = true;
    std::unique_ptr<MenuRenderer> renderer_;
    std::vector<std::string> files_;
    bool files_dirty_ = true;
    bool env_done_ = false;
    int lang_ = 0;
    std::string error_;

    bool viewing_ = false;
    std::string path_;
    std::unique_ptr<MenuScene> scene_;
    bool missing_images_ = false; // scene_ has some that do not decode
    int page_ = 0, focus_ = -1, layer_sel_ = 0;
    std::vector<int> layers_;
    RenderOptions render_opts_;
    bool aspect43_ = true;
    SDL_Texture* target_ = nullptr;

    std::unique_ptr<Imgs> imgs_;
    std::vector<SDL_Texture*> imgs_textures_;
    int image_ = 0;
    bool imgs_grid_ = true;
};

} // namespace

GT3R_REGISTER_SCREEN(menu_viewer, "menu", "Menu viewer",
                     "Compose original menu screens (.pmb) and browse IMGS image sets.", 60,
                     [] { return std::make_unique<MenuScreen>(); });

} // namespace gt3r
