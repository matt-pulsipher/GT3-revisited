// Music jukebox: the sequenced menu music (music/music.seq, played through
// the SPU2-style sequencer) and the streamed soundtrack (bgm/*.ads), from
// the disc or a mod.

#include "app/app.h"
#include "app/menu_tools.h"
#include "app/screen_registry.h"
#include "formats/bgm_index.h"

#include <algorithm>
#include <map>

namespace gt3r {

namespace {

class JukeboxScreen : public Screen {
public:
    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool clickable(float x, float y) const override { return tools_.at(x, y) || list_.at(x, y) >= 0; }
    void cancel_contact() override { pointer_.clear(); list_.cancel(); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }

    void update(App& app, double dt) override {
        if (!loaded_) load(app);
        const MenuInput& m = app.menu();
        const int n = int(tracks_.size());
        const auto actions = pointer_.take();
        const int tool = tools_.clicked(actions, Back);
        if (m.pressed(PadButton::Triangle) || tool == Back) {
            app.audio().stop_music();
            app.save_config();
            return app.pop();
        }
        if (const int i = list_.update(m, actions, dt, n); i >= 0) play(app, i);
        const int volume = tool == Quieter ? -1 : tool == Louder ? 1 : m.horizontal();
        if (volume) app.audio().set_music_volume(app.audio().music_volume() + 0.05f * volume);
        if (m.pressed(PadButton::Circle) || tool == Stop) {
            app.audio().stop_music();
            playing_ = -1;
        }
        if (m.pressed(PadButton::Square) || tool == Reverb) {
            VoiceMixer& v = app.audio().voices();
            v.set_reverb(v.reverb_mode() == SpuReverb::Off ? SpuReverb::StudioC : SpuReverb::Off, 0x0FFF, 0x0FFF);
        }
        // Auto-advance when a streamed track ends (sequences loop forever).
        if (playing_ >= 0 && !app.audio().music_playing() && n) play(app, (playing_ + 1) % n);
    }

    void render(App& app, Ui& ui) override {
        const int rev = app.audio().voices().reverb_mode();
        const std::string reverb = std::string("Reverb  ") + SpuReverb::mode_name(rev);
        const std::string volume = std::to_string(int(app.audio().music_volume() * 100 + 0.5f)) + "%";
        tools_.header(ui, "Jukebox", std::to_string(tracks_.size()) + " tracks", Back,
                      {{Stop, "Stop"}, {Reverb, reverb, rev != SpuReverb::Off, 138},
                       {Quieter, "-"}, {0, volume, false, 48}, {Louder, "+"}});
        UiRect r = menu_body(ui);
        if (playing_ >= 0) {
            r.h -= 40;
            const auto& track = tracks_[size_t(playing_)];
            const double pos = app.audio().music_position(), len = app.audio().music_length();
            char time[80];
            const bool looping = track.sequence >= 0 && app.audio().replaced_sequence() < 0;
            if (looping)
                std::snprintf(time, sizeof(time), "%d:%02d   loop %d:%02d   x%d   %d voices", int(pos) / 60, int(pos) % 60,
                              int(len) / 60, int(len) % 60, app.audio().sequencer().loops_completed(), app.audio().voices().active_voices());
            else std::snprintf(time, sizeof(time), "%d:%02d / %d:%02d", int(pos) / 60, int(pos) % 60, int(len) / 60, int(len) % 60);
            const float width = Ui::measure(time, 15) + 16;
            ui.fill(r.x, r.bottom(), r.w, 40, ui.palette().panel);
            ui.label({r.x + 12, r.bottom(), r.w - width - 28, 40}, track.title, 16, ui.palette().bright);
            ui.label({r.right() - width, r.bottom(), width - 10, 40}, time, 15, ui.palette().ink, 1);
            if (!looping && len > 0) ui.bar(r.x, r.bottom(), r.w, 3, float(pos / len), ui.palette().edge);
        }
        if (tracks_.empty()) menu_note(ui, r, error_.empty() ? "No tracks found" : error_, true);
        else list_.draw(ui, r, int(tracks_.size()), [&](int i, UiRect box, bool selected, bool pressed) {
            const Track& t = tracks_[size_t(i)];
            const char* source = t.sequence >= 0 ? (t.recording ? "MOD" : "SEQ") : "ADS";
            const float split = box.w * 0.55f;
            const auto& p = ui.palette();
            if (selected || pressed) ui.selection(box, pressed);
            else ui.fill(box.x, box.bottom() - 1, box.w, 1, Color{189, 205, 244, 43});
            ui.label({box.x + 14, box.y, split - 28, box.h}, t.title, 16, p.ink);
            const Color ink = selected || pressed ? p.ink : p.muted;
            ui.label({box.x + split, box.y, box.w - split - 64, box.h}, t.artist, 15, ink);
            ui.label({box.right() - 60, box.y, 47, box.h}, source, 14, ink, 1);
            if (i == playing_) ui.fill(box.x + 5, box.y + 6, 4, box.h - 12, p.bright);
        });
        menu_footer(ui, "{Cross} Play   {Circle} Stop   {Left/Right} Volume   {Square} Reverb   {Triangle} Back");
    }

private:
    enum { Back = 1, Stop, Quieter, Louder, Reverb };
    PointerInput pointer_;
    MenuTools tools_;
    MenuList list_;

    struct Track {
        std::string title, artist;
        std::string file; // streamed: path under bgm/
        int sequence = -1; // sequenced: index into music.seq
        bool recording = false; // a mod's recording plays for the sequence (AudioEngine::sequence_file)
    };

    void load(App& app) {
        loaded_ = true;
        // Sequenced music: one entry per sequence, named by the game's ids
        // that use it.
        std::map<u32, Track> seqs;
        for (const sound::MusicEntry& e : app.audio().music_index(*app.vfs())) {
            Track& t = seqs[e.sequence];
            if (t.sequence < 0) {
                t.sequence = int(e.sequence);
                t.title = e.title + " -";
                t.artist = e.artist;
            }
            t.title += " " + e.name;
        }
        for (auto& [i, t] : seqs) {
            t.recording = !app.audio().sequence_file(*app.vfs(), t.sequence).empty();
            tracks_.push_back(std::move(t));
        }

        auto inf = app.vfs()->read("bgm/ads.inf");
        if (!inf) {
            if (tracks_.empty()) error_ = "bgm/ads.inf not found";
            return;
        }
        std::vector<BgmTrack> bgm;
        try {
            bgm = parse_bgm_index(*inf);
        } catch (const std::exception& e) {
            error_ = e.what();
        }
        // Keep only tracks whose stream exists (mods may add or remove).
        for (const BgmTrack& b : bgm) {
            if (!app.vfs()->exists("bgm/" + b.file)) continue;
            tracks_.push_back({b.title.empty() ? b.name : b.title, b.artist, b.file, -1});
        }
    }

    void play(App& app, int idx) {
        const Track& t = tracks_[idx];
        bool ok = t.sequence >= 0 ? app.audio().play_sequence(*app.vfs(), t.sequence)
                                  : app.audio().play_music(*app.vfs(), "bgm/" + t.file, false);
        playing_ = ok ? idx : -1;
    }

    std::vector<Track> tracks_;
    std::string error_;
    bool loaded_ = false;
    int playing_ = -1;
};

} // namespace

std::unique_ptr<Screen> make_jukebox_screen() { return std::make_unique<JukeboxScreen>(); }

GT3R_REGISTER_PLAYER_SCREEN(jukebox, "jukebox", "Music jukebox", "Play the soundtrack streamed from your disc.", 6,
                     [] { return make_jukebox_screen(); });

} // namespace gt3r
