// Asset browser: navigates the merged (disc + mods) filesystem and previews
// textures and audio. Doubles as the first consumer of the format decoders. Each texture shows
// its texture pack key (and the mod replacing it); Square saves the file's textures as the
// texture dump does (formats/texture_pack.h).

#include "app/app.h"
#include "app/menu_search.h"
#include "app/menu_tools.h"
#include "app/screen_registry.h"
#include "base/log.h"
#include "formats/clut_animation.h"
#include "formats/pcsx2_textures.h"
#include "formats/tex1.h"
#include "formats/texture_pack.h"

#include <algorithm>

namespace gt3r {

namespace {

struct Preview {
    std::string path;
    std::string summary;
    std::vector<SDL_Texture*> textures;
    std::vector<std::string> labels;
    Bytes head; // first bytes for a hex view
    int current = 0;

    void clear() {
        for (SDL_Texture* t : textures) SDL_DestroyTexture(t);
        textures.clear();
        labels.clear();
        path.clear();
        head.clear();
        summary.clear();
        current = 0;
    }
};

bool ends_with(const std::string& s, std::string_view suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

class BrowserScreen : public Screen {
public:
    explicit BrowserScreen(std::string open_path) : open_path_(std::move(open_path)) {}
    ~BrowserScreen() override { preview_.clear(); }

    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool clickable(float x, float y) const override {
        if (search_.active()) return search_.clickable(x, y);
        return tools_.at(x, y) || index_.list.at(x, y) >= 0;
    }
    void cancel_contact() override { pointer_.clear(); index_.list.cancel(); hex_.stop(); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); search_.event(e); }

    void update(App& app, double dt) override {
        if (entries_dirty_) refresh(app);
        if (!open_path_.empty()) { // jump straight to a file (--browse)
            std::string path = normalize_vfs_path(open_path_);
            open_path_.clear();
            dir_ = path.substr(0, path.find_last_of('/') + 1);
            refresh(app);
            auto it = std::find(entries_.begin(), entries_.end(), path.substr(dir_.size()));
            if (it != entries_.end()) {
                index_.focus(int(it - entries_.begin()));
                open(app, path);
            }
        }
        const MenuInput& m = app.menu();
        const auto actions = pointer_.take();
        const int tool = tools_.clicked(actions, Back);
        if (search_.active()) {
            if (search_.update(m, actions, index_.query)) filter(index_.current());
            return;
        }
        if (tool == Find || search_.requested(m)) {
            cancel_contact();
            search_.open(app.window(), "Find in folder", index_.query);
            return;
        }
        if (tool == Clear || m.pressed(PadButton::R2)) {
            index_.query.clear();
            filter(index_.current());
            return;
        }
        const int step = tool == Previous ? -1 : tool == Next ? 1 : m.horizontal();
        const int textures = int(preview_.textures.size());
        if (textures && step) preview_.current = (preview_.current + step + textures) % textures;
        if (tool == Back || m.pressed(PadButton::Triangle)) {
            if (dir_.empty()) {
                app.audio().stop_music();
                app.pop();
                return;
            }
            std::string prev = dir_;
            dir_.pop_back();
            dir_ = dir_.substr(0, dir_.find_last_of('/') + 1);
            refresh(app);
            std::string name = prev.substr(dir_.size());
            auto it = std::find(entries_.begin(), entries_.end(), name);
            index_.focus(it == entries_.end() ? 0 : int(it - entries_.begin()));
            return;
        }
        hex_.tick(dt);
        for (const auto& a : actions) hex_.input(a);
        const int selected = index_.list.update(m, actions, dt, index_.size(), 25);
        if (selected >= 0) {
            const std::string& e = entries_[size_t(index_.row(selected))];
            if (e.back() == '/') {
                dir_ += e;
                refresh(app);
            } else {
                hex_ = {};
                open(app, dir_ + e);
            }
        }
        if (tool == Stop || m.pressed(PadButton::Circle)) app.audio().stop_music();
        if ((tool == Save || m.pressed(PadButton::Square)) && !preview_.path.empty()) save_textures(app, preview_.path);
    }

    void render(App& app, Ui& ui) override {
        const bool filtered = !index_.query.empty();
        tools_.header(ui, "Assets", "/" + dir_, Back, {{filtered ? Clear : Find, filtered ? "Clear" : "Find"}});
        const UiRect body = menu_body(ui);
        const bool playing = app.audio().music_playing();
        const bool preview = !preview_.path.empty() || playing;
        const UiRect area{body.x, body.y, preview ? std::floor(body.w * 0.4f) : body.w, body.h};
        index_.list.draw(ui, area, index_.size(), [&](int i, UiRect box, bool selected, bool held) {
            const auto& name = entries_[size_t(index_.row(i))];
            const bool folder = name.back() == '/';
            const std::string source = folder ? ">" : app.vfs()->source_of(dir_ + name);
            menu_row(ui, box, folder ? std::string_view(name).substr(0, name.size() - 1) : std::string_view(name),
                     source == "disc" ? "" : source, selected, false, true, held);
        });
        if (!index_.size()) menu_note(ui, area, filtered ? "No matches for " + index_.query : "Empty folder");
        if (preview) draw_preview(app, ui, {area.right() + 4, area.y, body.w - area.w - 4, body.h}, playing);
        menu_footer(ui, "{Cross} Open   {Triangle} Up   {L2} Find   {Left/Right} Texture   {Square} Save textures   {Circle} Stop");
        search_.draw(ui);
    }

private:
    enum { Back = 1, Find, Clear, Stop, Save, Previous, Next };
    MenuTools tools_;
    MenuSearch search_;
    MenuIndex index_;
    PointerInput pointer_;
    MenuScroll hex_;

    void draw_preview(App& app, Ui& ui, UiRect pane, bool playing) {
        const auto& p = ui.palette();
        ui.fill(pane.x, pane.y, pane.w, pane.h, p.panel);
        UiRect r = inset(pane, 10, 4);
        ui.label({r.x, r.y, r.w, 22}, preview_.path, 16, p.ink);
        ui.label({r.x, r.y + 22, r.w, 20}, preview_.summary, 15, p.muted);
        r.y += 46, r.h -= 46;
        if (playing) {
            const double pos = app.audio().music_position(), len = app.audio().music_length();
            r.h -= 46;
            ui.bar(r.x, r.bottom() + 20, r.w - 86, 5, len > 0 ? float(pos / len) : 0.0f, p.bright);
            tools_.draw(ui, {r.right() - 72, r.bottom(), 72, 46}, {{Stop, "Stop"}});
        }
        if (!preview_.textures.empty()) {
            r.h -= 68;
            const std::string number = std::to_string(preview_.current + 1) + " / " + std::to_string(preview_.textures.size());
            tools_.draw(ui, {r.x, r.bottom() + 22, r.w, 46}, {{Previous, "Prev"}, {0, number}, {Next, "Next"}, {Save, "Save textures"}});
            ui.label({r.x, r.bottom(), r.w, 22}, preview_.labels[preview_.current], 14, p.muted, 0.5f);
            SDL_Texture* t = preview_.textures[preview_.current];
            float tw, th;
            if (r.h > 0 && SDL_GetTextureSize(t, &tw, &th) && tw > 0 && th > 0) {
                const float scale = std::min({r.w / tw, r.h / th, 2.0f});
                const SDL_FRect dst{r.x + (r.w - tw * scale) / 2, r.y + (r.h - th * scale) / 2, tw * scale, th * scale};
                draw_checker(ui, dst);
                SDL_RenderTexture(ui.renderer(), t, nullptr, &dst);
            }
        } else if (!preview_.head.empty()) {
            const int n = int((preview_.head.size() + 7) / 8);
            hex_.layout(r, n * 18.0f, 18);
            MenuClip clip(ui, r);
            for (size_t row = 0; row < size_t(n); ++row) {
                char line[80];
                int o = std::snprintf(line, sizeof(line), "%04zx ", row * 8);
                for (size_t i = 0; i < 8 && row * 8 + i < preview_.head.size(); ++i)
                    o += std::snprintf(line + o, sizeof(line) - o, "%02x ", preview_.head[row * 8 + i]);
                for (size_t i = 0; i < 8 && row * 8 + i < preview_.head.size(); ++i) {
                    u8 c = preview_.head[row * 8 + i];
                    line[o++] = (c >= 32 && c < 127) ? char(c) : '.';
                }
                line[o] = 0;
                const UiRect cell = hex_.row(int(row));
                ui.text_mono(cell.x, cell.y + 4, line, p.ink);
            }
            hex_.draw(ui);
        }
    }

    void filter(int id) {
        index_.filter(int(entries_.size()), id, [&](int i) -> const auto& { return entries_[size_t(i)]; });
    }

    void refresh(App& app) {
        entries_ = app.vfs()->list_dir(dir_);
        entries_dirty_ = false;
        preview_.clear();
        hex_ = {};
        index_.query.clear();
        filter(0);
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

    // The file's textures into the texture dump folder, named by key.
    void save_textures(App& app, const std::string& path) {
        std::optional<Bytes> data = app.vfs()->read(path);
        if (!data) return;
        const std::string root = app.data_dir() + texture_pack::dump_folder(app.disc() ? app.disc()->info().serial : "");
        texture_pack::Dump dump(root, 0); // (one file: written when add_file returns)
        bool ok = true;
        dump.add_file(path, *data, &ok);
        preview_.summary = ok ? "Saved " + std::to_string(dump.textures()) + " texture(s) to " + root + "/" + path
                              : "Could not save to " + root;
    }

    void open(App& app, const std::string& path) {
        preview_.clear();
        preview_.path = path;
        if (ends_with(path, ".ads")) {
            preview_.summary = app.audio().play_music(*app.vfs(), path, false) ? "Playing audio stream"
                                                                                : "Could not play this stream";
            return;
        }
        auto data = app.vfs()->read(path);
        if (!data) {
            preview_.summary = "Could not read file";
            return;
        }
        preview_.head.assign(data->begin(), data->begin() + std::min<size_t>(data->size(), 128));
        char sz[64];
        std::snprintf(sz, sizeof(sz), "%zu bytes, source: %s", data->size(), app.vfs()->source_of(path).c_str());
        preview_.summary = sz;
        try {
            const std::shared_ptr<const texture_pack::Pack> pack = app.vfs()->textures();
            for (size_t off : find_tex1_sets(*data)) {
                ByteSpan sub = ByteSpan(*data).subspan(off);
                Tex1 set = Tex1::parse(sub);
                GsMemory gs;
                set.upload(sub, gs);
                const std::vector<u64> keys = texture_pack::keys_of_set(sub);
                const std::vector<u32> animated = ClutTextures(sub).records();
                for (size_t i = 0; i < set.textures.size(); ++i) {
                    Tex1::Image img = set.decode(gs, i);
                    if (img.width == 0 || img.height == 0 || img.width > 2048 || img.height > 2048) continue;
                    SDL_Texture* t = SDL_CreateTexture(app.renderer(), SDL_PIXELFORMAT_RGBA32,
                                                       SDL_TEXTUREACCESS_STATIC, int(img.width), int(img.height));
                    if (!t) continue;
                    SDL_UpdateTexture(t, nullptr, img.rgba.data(), int(img.width * 4));
                    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
                    preview_.textures.push_back(t);
                    const Tex0& t0 = set.textures[i].tex0;
                    char label[160];
                    std::snprintf(label, sizeof(label), "set @%zx tex %zu/%zu  %ux%u %s  key %s", off, i + 1,
                                  set.textures.size(), img.width, img.height, psm_name(t0.psm),
                                  i < keys.size() ? texture_pack::key_name(keys[i]).c_str() : "-");
                    std::string text = label;
                    if (std::binary_search(animated.begin(), animated.end(), u32(i))) text += "  animated";
                    if (pack && i < keys.size() && pack->contains(keys[i])) text += "  (replaced: " + pack->source_of(keys[i]) + ")";
                    preview_.labels.push_back(text);
                }
            }
        } catch (const std::exception& e) {
            LOG_WARN("Texture decode failed for %s: %s", path.c_str(), e.what());
        }
        if (!preview_.textures.empty()) preview_.summary += ", " + std::to_string(preview_.textures.size()) + " texture(s)";
    }

    std::string open_path_;
    std::string dir_;
    std::vector<std::string> entries_;
    bool entries_dirty_ = true;
    Preview preview_;
};

} // namespace

std::unique_ptr<Screen> make_browser_screen(const std::string& open_path) {
    return std::make_unique<BrowserScreen>(open_path);
}
GT3R_REGISTER_SCREEN(browser, "browser", "Asset browser",
                     "Browse game files; preview textures, play audio, see mod overrides.", 10,
                     [] { return make_browser_screen(); });

} // namespace gt3r
