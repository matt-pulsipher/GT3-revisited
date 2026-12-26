// Movie player: lists stream/*.pss and plays them (MPEG-2 video + PS-ADPCM
// audio) streamed from the disc through the VFS.
//
// GT3R_SKIP_MOVIES=1 makes game-flow movies (make_movie_screen) end at once.
// For non-interactive captures, GT3R_MOVIE=<vol path> starts that movie
// immediately and GT3R_MOVIE_START=<seconds> skips into it, e.g.
//   GT3R_MOVIE=stream/opening.pss GT3R_MOVIE_START=60 gt3r <iso> --screen movies --shot out.png

#include "app/app.h"
#include "app/menu_tools.h"
#include "app/screen_movies.h"
#include "app/screen_registry.h"
#include "base/log.h"
#include "video/ipu.h"
#include "video/movie_player.h"

#include <algorithm>
#include <cstdlib>
#include <string_view>

namespace gt3r {

namespace {

// "r_deepforest_full.pss" -> "Deepforest (reverse)": a readable list entry.
std::string movie_title(std::string_view file) {
    std::string n(file.substr(0, file.rfind('.')));
    if (n.size() > 5 && n.compare(n.size() - 5, 5, "_full") == 0) n.resize(n.size() - 5);
    bool reverse = n.rfind("r_", 0) == 0;
    if (reverse) n.erase(0, 2);
    bool start = true;
    for (char& c : n) {
        if (c == '_') c = ' ';
        if (start && c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
        start = c == ' ';
    }
    return reverse ? n + " (reverse)" : n;
}

} // namespace

namespace {

class MoviesScreen : public Screen {
public:
    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool clickable(float x, float y) const override {
        return playing_ >= 0 || tools_.at(x, y) || (gallery_ ? stills_ : movies_).at(x, y) >= 0;
    }
    void cancel_contact() override { pointer_.clear(); movies_.cancel(); stills_.cancel(); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }

    void update(App& app, double dt) override {
        if (!loaded_) load(app);
        const MenuInput& m = app.menu();
        const auto actions = pointer_.take();
        const int tool = tools_.clicked(actions, Back);
        const bool back = tool == Back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
        if (playing_ >= 0) {
            player_.update(app.renderer());
            if (back || player_.finished()) return stop();
            const int n = int(files_.size());
            if (tool == Next || m.pressed(PadButton::R1)) return play(app, (playing_ + 1) % n);
            if (tool == Previous || m.pressed(PadButton::L1)) return play(app, (playing_ + n - 1) % n);
            const bool pause = tool == Pause || m.pressed(PadButton::Cross) || m.pressed(PadButton::Start);
            if (pause) player_.set_paused(!player_.paused());
            if (tool == Info || m.pressed(PadButton::Square)) overlay_ = !overlay_;
            const int volume = tool == Quieter ? -1 : tool == Louder ? 1 : m.horizontal();
            if (volume) {
                volume_ = std::clamp(volume_ + 0.05f * volume, 0.0f, 1.0f);
                player_.set_volume(volume_);
            }
            hide_ -= dt;
            if (pause || volume || tool || player_.paused() || overlay_) hide_ = 3;
            for (const auto& a : actions) {
                if (a.kind == MenuAction::Kind::Hover) hide_ = 3;
                if (a.kind == MenuAction::Kind::Click && !tool) hide_ = hide_ <= 0 || player_.paused() ? 3 : 0;
            }
            return;
        }
        if (back && !gallery_) return app.pop();
        if (back || tool == Gallery || m.pressed(PadButton::Square)) {
            cancel_contact();
            gallery_ = !gallery_;
            return;
        }
        if (gallery_) stills_.update(m, actions, dt, int(previews_.entries().size()));
        else if (int i = movies_.update(m, actions, dt, int(files_.size())); i >= 0) play(app, i);
    }

    ~MoviesScreen() override {
        stop();
        if (still_tex_) SDL_DestroyTexture(still_tex_);
    }

    void render(App&, Ui& ui) override {
        if (playing_ >= 0) return render_playback(ui);
        if (gallery_) return render_gallery(ui);
        tools_.header(ui, "Movie theater", std::to_string(files_.size()) + " movies", Back, {{Gallery, "Course stills"}});
        UiRect r = menu_body(ui);
        if (files_.empty()) menu_note(ui, r, error_.empty() ? "No movies found" : error_, true);
        else {
            if (!error_.empty()) r = menu_message(ui, r, error_, true);
            movies_.draw(ui, r, int(files_.size()), [&](int i, UiRect box, bool selected, bool pressed) {
                const auto& file = files_[size_t(i)];
                menu_row(ui, box, movie_title(file.name), file.name, selected, false, true, pressed);
            });
        }
        menu_footer(ui, "{Cross} Play   {Square} Course stills   {Triangle} Back");
    }

private:
    enum { Back = 1, Gallery, Pause, Previous, Next, Quieter, Louder, Info };
    PointerInput pointer_;
    MenuTools tools_;
    MenuList movies_, stills_;
    double hide_ = 0;

    struct MovieFile {
        std::string path, name;
        u64 size = 0;
    };

    void load(App& app) {
        loaded_ = true;
        volume_ = app.audio().music_volume();
        Vfs& vfs = *app.vfs();
        for (const std::string& name : vfs.list_dir("stream")) {
            if (name.size() < 4 || name.substr(name.size() - 4) != ".pss") continue;
            MovieFile f{"stream/" + name, name, 0};
            if (const Volume::Entry* e = vfs.base() ? vfs.base()->find(f.path) : nullptr) f.size = e->size;
            files_.push_back(f);
        }
        previews_.load(vfs);
        if (std::getenv("GT3R_MOVIE_STILLS")) gallery_ = true;
        if (const char* env = std::getenv("GT3R_MOVIE")) {
            std::string want = normalize_vfs_path(env);
            for (size_t i = 0; i < files_.size(); ++i)
                if (files_[i].path == want) {
                    const char* start = std::getenv("GT3R_MOVIE_START");
                    play(app, int(i), start ? std::atof(start) : 0.0);
                    player_.wait_for_frame(30.0); // deterministic --shot captures
                    overlay_ = true;
                }
        }
    }

    void play(App& app, int idx, double start = 0.0) {
        stop();
        try {
            app.audio().stop_music();
            player_.set_audio_device(app.audio().output_device_id());
            player_.start(video::open_movie(*app.vfs(), files_[idx].path), volume_, start);
            playing_ = idx;
            movies_.focus(idx);
            hide_ = 3;
            error_.clear();
        } catch (const std::exception& e) {
            error_ = files_[idx].name + ": " + e.what();
            LOG_ERROR("Cannot play %s: %s", files_[idx].path.c_str(), e.what());
        }
    }

    void stop() {
        if (playing_ >= 0 && player_.active())
            LOG_INFO("Movie %s: %s", files_[size_t(playing_)].path.c_str(), player_.summary().c_str());
        player_.stop();
        playing_ = -1;
    }

    // Course preview stills from stream/course.ipic (IPU pictures).
    void render_gallery(Ui& ui) {
        const auto& entries = previews_.entries();
        tools_.header(ui, "Course stills", std::to_string(entries.size()) + " images", Back);
        const UiRect r = menu_body(ui);
        const float list = r.w * 0.36f;
        if (entries.empty()) menu_note(ui, r, "stream/course.ipic not found", true);
        else {
            stills_.draw(ui, {r.x, r.y, list, r.h}, int(entries.size()), [&](int i, UiRect box, bool selected, bool pressed) {
                menu_row(ui, box, entries[size_t(i)].name, "", selected, false, true, pressed);
            });
            const std::string& name = entries[size_t(stills_.selected)].name;
            if (name != still_name_) {
                still_name_ = name;
                if (still_tex_) SDL_DestroyTexture(still_tex_);
                still_tex_ = nullptr;
                if (const video::RgbaImage* img = previews_.image(name)) {
                    still_tex_ = SDL_CreateTexture(ui.renderer(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
                                                   img->width, img->height);
                    if (still_tex_) SDL_UpdateTexture(still_tex_, nullptr, img->rgba.data(), img->width * 4);
                }
            }
            if (still_tex_) {
                // 4:3 picture in the area right of the list.
                const float h = std::min(r.h, (r.w - list) * 0.75f), w = h * 4 / 3;
                const SDL_FRect dst{r.x + (r.w + list - w) / 2, r.y + (r.h - h) / 2, w, h};
                SDL_RenderTexture(ui.renderer(), still_tex_, nullptr, &dst);
            } else menu_note(ui, {r.x + list, r.y, r.w - list, r.h}, "Cannot decode " + name, true);
        }
        menu_footer(ui, "{Up/Down} Course   {Square} Movies   {Triangle} Back");
    }

    void render_playback(Ui& ui) {
        ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0});
        player_.draw(ui.renderer(), player_.fit_4_3(0, 0, ui.width(), ui.height()));
        tools_.clear();
        if (hide_ <= 0 && !overlay_) return;
        const UiRect s = ui.safe();
        const UiRect bar{s.x, s.bottom() - 48, s.w, 48};
        const video::MovieInfo& info = player_.info();
        const double pos = player_.position(), len = info.estimated_seconds();
        char time[48];
        std::snprintf(time, sizeof(time), "%d:%02d / %d:%02d", int(pos) / 60, int(pos) % 60, int(len) / 60, int(len) % 60);
        const std::string volume = std::to_string(int(volume_ * 100 + 0.5f)) + "%";
        ui.fill(0, bar.y - 34, ui.width(), ui.height() - bar.y + 34, Color{0, 0, 0, 206});
        ui.label({bar.x + 8, bar.y - 34, bar.w - 165, 30}, movie_title(files_[playing_].name), 16, ui.palette().ink);
        ui.label({bar.right() - 152, bar.y - 34, 144, 30}, time, 15, ui.palette().ink, 1);
        ui.bar(bar.x, bar.y - 4, bar.w, 3, len > 0 ? float(std::min(1.0, pos / len)) : 0, ui.palette().edge);
        tools_.draw(ui, bar, {{Back, "Stop"}, {Previous, "Prev"}, {Pause, player_.paused() ? "Play" : "Pause", true, 78},
                              {Next, "Next"}, {Quieter, "-"}, {0, volume, false, 48}, {Louder, "+"}, {Info, "Info", overlay_}});
        if (!overlay_) return;
        const video::MoviePlayer::Stats st = player_.stats();
        char line[160];
        ui.fill(0, 0, ui.width(), s.y + 50, Color{0, 0, 0, 192});
        std::snprintf(line, sizeof(line), "%s  %dx%d %.2f fps %s  %s", files_[playing_].name.c_str(), info.width,
                      info.height, info.frame_rate, player_.field_split() ? "(2 fields/frame)" : "progressive",
                      info.has_audio ? (std::to_string(info.audio_rate) + " Hz ADPCM").c_str() : "no audio");
        ui.label({s.x + 8, s.y, s.w - 16, 25}, line, 15, ui.palette().ink);
        std::snprintf(line, sizeof(line), "decode %.1f ms (max %.1f)  shown %llu  dropped %llu  A/V %+.0f ms  clock: %s",
                      st.decode_ms_avg, st.decode_ms_max, (unsigned long long)st.shown,
                      (unsigned long long)st.dropped, st.av_drift_ms, st.audio ? "audio" : "wall");
        ui.label({s.x + 8, s.y + 22, s.w - 16, 25}, line, 14, ui.palette().muted);
    }

    std::vector<MovieFile> files_;
    std::string error_;
    bool loaded_ = false;
    int playing_ = -1;
    bool overlay_ = false;
    float volume_ = 0.8f;
    video::MoviePlayer player_;
    video::CoursePreviews previews_;
    bool gallery_ = false;
    std::string still_name_;
    SDL_Texture* still_tex_ = nullptr;
};

// Full-screen playback used by the game flow (see screen_movies.h).
class MovieScreen : public Screen {
public:
    MovieScreen(std::string path, std::function<void(App&)> on_done, MovieScreenOptions opt)
        : path_(std::move(path)), on_done_(std::move(on_done)), opt_(opt) {}
    ~MovieScreen() override {
        if (player_.active()) LOG_INFO("Movie %s: %s", path_.c_str(), player_.summary().c_str()); // quit while playing
    }

    void update(App& app, double) override {
        if (!started_) {
            started_ = true;
            if (std::getenv("GT3R_SKIP_MOVIES")) return finish(app); // developer shortcut
            float volume = opt_.volume >= 0 ? opt_.volume : app.audio().music_volume();
            try {
                if (opt_.stop_music) app.audio().stop_music();
                Vfs* vfs = app.vfs();
                if (!vfs) throw FormatError("no disc");
                player_.set_audio_device(app.audio().output_device_id());
                if (opt_.loop) {
                    std::string path = path_;
                    // (keep: the Vfs, and its disc, outlive a disc opened meanwhile)
                    player_.start_loop([vfs, keep = vfs->weak_from_this().lock(), path] {
                        return video::open_movie(*vfs, path);
                    }, volume);
                } else {
                    player_.start(video::open_movie(*vfs, path_), volume);
                }
            } catch (const std::exception& e) {
                LOG_ERROR("Cannot play %s: %s", path_.c_str(), e.what());
                return finish(app);
            }
        }
        player_.update(app.renderer());
        const MenuInput& m = app.menu();
        bool skip = opt_.skippable &&
                    (m.pressed(PadButton::Cross) || m.pressed(PadButton::Start) || m.pressed(PadButton::Circle));
        if (skip && opt_.skipped) *opt_.skipped = true;
        if (skip || (!opt_.loop && player_.finished())) finish(app);
    }

    bool follows_aspect() const override { return true; } // the game's own movies

    void render(App&, Ui& ui) override {
        ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0});
        player_.draw(ui.renderer(), player_.fit_4_3(0, 0, ui.width(), ui.height()));
    }

private:
    void finish(App& app) {
        if (done_) return;
        done_ = true;
        if (player_.active()) LOG_INFO("Movie %s: %s", path_.c_str(), player_.summary().c_str());
        player_.stop();
        app.pop();
        if (on_done_) on_done_(app);
    }

    std::string path_;
    std::function<void(App&)> on_done_;
    MovieScreenOptions opt_;
    video::MoviePlayer player_;
    bool started_ = false, done_ = false;
};

} // namespace

std::unique_ptr<Screen> make_movie_screen(const std::string& vfs_path, std::function<void(App&)> on_done,
                                          MovieScreenOptions options) {
    return std::make_unique<MovieScreen>(vfs_path, std::move(on_done), options);
}

void play_movie(App& app, const std::string& vfs_path, std::function<void(App&)> on_done, MovieScreenOptions options) {
    app.push(make_movie_screen(vfs_path, std::move(on_done), options));
}

// Boot flow: the opening movie (skippable), then the game menus.
std::unique_ptr<Screen> make_boot_screen() {
    return make_movie_screen("stream/opening.pss", [](App& app) {
        for (const ScreenEntry& e : screen_registry())
            if (std::string_view(e.id) == "gt3menu") return app.push(e.factory());
        LOG_ERROR("boot: no gt3menu screen registered");
    });
}

GT3R_REGISTER_PLAYER_SCREEN(boot, "boot", "Play", "Opening movie, then the game's title menu.", 0,
                     [] { return make_boot_screen(); });
GT3R_REGISTER_PLAYER_SCREEN(movies, "movies", "Movie theater", "Watch the game's movies: opening, endings and more.", 9,
                     [] { return std::make_unique<MoviesScreen>(); });

} // namespace gt3r
