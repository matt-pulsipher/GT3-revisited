// Sound test: browse and play the game's sound effects through the SPU2-style
// voice mixer, and rev any car's engine with the pressure-sensitive Cross
// button (analog trigger in the default bindings). Effects whose region has
// the effect-send flag go through the reverb (R2 toggles the game's studio C
// setting; L2 steps through Gaussian, cubic and sinc interpolation).

#include "app/app.h"
#include "app/menu_tools.h"
#include "app/screen_registry.h"
#include "audio/engine_sound.h"
#include "formats/sound/inst.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <cstdio>
#include <memory>

namespace gt3r {

namespace {

constexpr const char* kInstBanks[] = {"sound/gt3sys.ins", "sound/gt3se01.ins", "sound/gt3se02.ins",
                                      "sound/menu.ins",   "sound/sys.ins",     "sound/se01.ins",
                                      "music/music.ins"};

class SoundScreen : public Screen {
public:
    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool clickable(float x, float y) const override {
        return engines_.active() || tools_.at(x, y) || effects_.at(x, y) >= 0 || pedal_.contains(x, y);
    }
    void cancel_contact() override { pointer_.clear(); effects_.cancel(); pressing_ = false; }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }

    void update(App& app, double dt) override {
        if (!loaded_) load(app);
        VoiceMixer& mixer = app.audio().voices();
        const MenuInput& m = app.menu();
        const PadState& pad = app.input().pad(0);

        const auto actions = pointer_.take();
        const int tool = tools_.clicked(actions, Back);
        const int ne = int(engine_ids_.size());
        if (engines_.active()) {
            const int engine = engines_.update(m, actions, dt);
            if (engine >= 0 && engine < ne) {
                engine_sel_ = engine;
                load_engine(app);
            }
            return;
        }
        if (tool == Back || m.pressed(PadButton::Triangle)) {
            engine_.stop(mixer);
            stop_effects(mixer);
            return app.pop();
        }
        if (tool == Engine && ne) {
            cancel_contact();
            std::vector<std::string> names;
            for (int id : engine_ids_) names.push_back(engine_name(id));
            engines_.open("Engine", std::move(names), engine_sel_);
            return;
        }
        const int n = int(entries_.size());
        if (n && m.vertical()) effects_.focus(std::clamp(effects_.selected + m.vertical(), 0, n - 1));
        const int hit = effects_.update(MenuInput{}, actions, dt, n);
        if (n && (hit >= 0 || m.pressed(PadButton::Square))) play_effect(mixer, entries_[size_t(effects_.selected)]);
        if (tool == Stop || m.pressed(PadButton::Circle)) stop_effects(mixer);
        std::erase_if(fx_voices_, [&](VoiceId v) { return !mixer.playing(v); });
        const int step = tool == Previous ? -1 : tool == Next ? 1 :
            m.horizontal() + (m.pressed(PadButton::R1) ? 10 : 0) - (m.pressed(PadButton::L1) ? 10 : 0);
        if (ne && step) {
            engine_sel_ = std::clamp(engine_sel_ + step, 0, ne - 1);
            load_engine(app);
        }
        if (tool == Variant || m.pressed(PadButton::Start)) {
            variant_ = (variant_ + 1) % 8;
            load_engine(app);
        }
        if (tool == View || m.pressed(PadButton::Select))
            engine_.set_view(EngineSound::View((int(engine_.view()) + 1) % int(EngineSound::View::Count)));
        if (tool == Reverb || m.pressed(PadButton::R2))
            mixer.set_reverb(mixer.reverb_mode() == SpuReverb::Off ? SpuReverb::StudioC : SpuReverb::Off, 0x0FFF, 0x0FFF);
        if (tool == Interpolation || m.pressed(PadButton::L2))
            mixer.set_interpolation(VoiceMixer::Interpolation((int(mixer.interpolation()) + 1) % 3));

        for (const auto& a : actions) {
            if (a.kind == MenuAction::Kind::Press) pressing_ = pedal_.contains(a.x, a.y);
            if (pressing_ && (a.kind == MenuAction::Kind::Press || a.kind == MenuAction::Kind::Drag))
                pressure_ = std::clamp((a.x - pedal_.x) / std::max(pedal_.w, 1.0f), 0.0f, 1.0f);
            if (a.kind == MenuAction::Kind::Click || a.kind == MenuAction::Kind::DragEnd) pressing_ = false;
        }

        // Engine simulation: throttle from Cross pressure, rpm chases a
        // throttle-dependent target with a rev limiter.
        throttle_ = std::max(pad.press(PadButton::Cross) / 255.0f, pressing_ ? pressure_ : 0.0f);
        if (engine_.loaded()) {
            float thr = throttle_;
            if (limiter_ > 0) {
                limiter_ -= dt;
                thr = 0;
            }
            float target = idle_ + thr * (redline_ + 400 - idle_);
            float rate = target > rpm_ ? 2500.0f + 6000.0f * thr : 3500.0f;
            float step = rate * float(dt);
            rpm_ = target > rpm_ ? std::min(target, rpm_ + step) : std::max(target, rpm_ - step);
            if (rpm_ >= redline_) {
                rpm_ = redline_;
                limiter_ = 0.06;
            }
            engine_.update(mixer, rpm_, thr, dt);
        }
    }

    void render(App& app, Ui& ui) override {
        const VoiceMixer& mx = app.audio().voices();
        const char* interp = mx.interpolation() == VoiceMixer::Interpolation::Gaussian ? "Gaussian" :
                             mx.interpolation() == VoiceMixer::Interpolation::Cubic ? "Cubic" : "Sinc";
        const std::string reverb = std::string("Reverb  ") + SpuReverb::mode_name(mx.reverb_mode());
        tools_.header(ui, "Sound test", std::to_string(mx.active_voices()) + " voices", Back,
                      {{Stop, "Stop effects"}, {Reverb, reverb, mx.reverb_mode() != SpuReverb::Off, 138},
                       {Interpolation, interp, false, 92}});
        UiRect r = menu_body(ui);
        if (!error_.empty()) r = menu_message(ui, r, error_, true, 1);
        const float w = std::floor(r.w * 0.38f);
        render_effects(ui, {r.x, r.y, w, r.h});
        render_engine(ui, {r.x + w + 4, r.y, r.w - w - 4, r.h});
        menu_footer(ui, "{Square} Play   {Circle} Stop   {Cross} Throttle   {Left/Right} Engine   {Start} Variant   {Select} View   {Triangle} Back");
        engines_.draw(ui);
    }

private:
    enum { Back = 1, Stop, Reverb, Interpolation, Previous, Next, Engine, Variant, View };
    PointerInput pointer_;
    MenuTools tools_;
    MenuList effects_;
    MenuChoices engines_;
    UiRect pedal_{};
    bool pressing_ = false;
    float pressure_ = 0;
    static std::string engine_name(int id) {
        char name[24];
        std::snprintf(name, sizeof(name), "Engine %05d", id);
        return name;
    }

    struct Entry {
        std::string label;
        int bank = 0;
        int first = 0, last = 0;
        bool loops = false;
        bool wet = false; // effect send (region flags bit 0)
    };


    void load(App& app) {
        loaded_ = true;
        Vfs& vfs = *app.vfs();
        for (const char* path : kInstBanks) {
            std::shared_ptr<sound::InstBank> b;
            if (auto bytes = vfs.read(path)) {
                try {
                    b = std::make_shared<sound::InstBank>(sound::InstBank::parse(*bytes));
                } catch (const std::exception& e) {
                    error_ = std::string(path) + ": " + e.what();
                }
            }
            banks_.push_back(b);
        }
        // Named effects first, then every region of every bank.
        if (auto inf = vfs.read("sound/se.inf")) {
            try {
                for (const sound::SoundEffect& e : sound::parse_se_index(*inf))
                    if (e.bank < 3 && banks_[e.bank] && e.last < banks_[e.bank]->regions.size())
                        entries_.push_back({e.name, e.bank, e.first, e.last, loops(e.bank, e.first),
                                            banks_[e.bank]->regions[e.first].reverb()});
            } catch (const std::exception& e) {
                error_ = std::string("se.inf: ") + e.what();
            }
        }
        for (size_t b = 0; b < banks_.size(); ++b) {
            if (!banks_[b]) continue;
            std::string name = kInstBanks[b];
            name = name.substr(name.find('/') + 1);
            for (size_t r = 0; r < banks_[b]->regions.size(); ++r) {
                char label[48];
                std::snprintf(label, sizeof(label), "%s #%zu", name.c_str(), r);
                entries_.push_back({label, int(b), int(r), int(r), loops(int(b), int(r)),
                                    banks_[b]->regions[r].reverb()});
            }
        }
        for (const std::string& f : vfs.list_dir("sound/engine")) {
            if (f.empty() || f.back() == '/') continue;
            if (f.size() == 5) engine_ids_.push_back(std::atoi(f.c_str()));
        }
        std::sort(engine_ids_.begin(), engine_ids_.end());
        load_engine(app);
    }

    bool loops(int bank, int region) const {
        const auto& b = banks_[bank];
        return b && b->decode_region(region).looped;
    }

    void load_engine(App& app) {
        engine_.stop(app.audio().voices());
        if (engine_ids_.empty()) return;
        std::string err;
        if (!engine_.load(*app.vfs(), engine_ids_[engine_sel_], variant_, &err)) {
            error_ = err;
            return;
        }
        const auto* ref = engine_.engine_bank() ? engine_.engine_bank() : engine_.exhaust_bank();
        idle_ = std::max(800.0f, float(ref->layers.front().base_rpm));
        redline_ = float(ref->layers.back().base_rpm) + 500.0f;
        rpm_ = idle_;
    }

    void play_effect(VoiceMixer& mixer, const Entry& e) {
        const auto& b = banks_[e.bank];
        for (int r = e.first; r <= e.last; ++r) {
            const sound::InstRegion& reg = b->regions[r];
            int l, rr;
            sound::pan_gains(reg.pan, l, rr);
            VoiceParams p{b->adpcm,
                          reg.address,
                          reg.pitch(),
                          s16(std::min(0x3FFF, (reg.volume * l) >> 14)),
                          s16(std::min(0x3FFF, (reg.volume * rr) >> 14)),
                          reg.adsr1,
                          reg.adsr2,
                          reg.reverb(),
                          reg.priority};
            VoiceId v = mixer.key_on(p);
            if (v.valid()) fx_voices_.push_back(v);
        }
        playing_ = e.label;
    }

    void stop_effects(VoiceMixer& mixer) {
        for (VoiceId v : fx_voices_) mixer.key_off(v);
        fx_voices_.clear();
    }

    void render_effects(Ui& ui, UiRect r) {
        const int n = int(entries_.size());
        if (n) r.h -= 30;
        effects_.draw(ui, r, n, [&](int idx, UiRect box, bool selected, bool held) {
            const Entry& e = entries_[size_t(idx)];
            char info[32];
            if (e.first == e.last) std::snprintf(info, sizeof(info), "%s%s", e.wet ? "wet " : "", e.loops ? "loop" : "");
            else
                std::snprintf(info, sizeof(info), "%s%dch%s", e.wet ? "wet " : "", e.last - e.first + 1,
                              e.loops ? " loop" : "");
            menu_row(ui, box, e.label, info, selected, false, true, held);
            if (e.label == playing_ && !fx_voices_.empty()) ui.fill(box.x + 5, box.y + 6, 4, box.h - 12, ui.palette().bright);
        });
        if (n) {
            const Entry& e = entries_[size_t(effects_.selected)];
            const auto& region = banks_[e.bank]->regions[e.first];
            char line[96];
            std::snprintf(line, sizeof(line), "%u Hz  vol %d  %s", unsigned(std::lround(sound::game_pitch_rate(region.pitch()))),
                          region.volume, region.reverb() ? "reverb send" : "dry");
            ui.label({r.x + 12, r.bottom(), r.w - 24, 30}, line, 15, ui.palette().muted);
        }
    }

    void render_engine(Ui& ui, UiRect pane) {
        pedal_ = {};
        if (engine_ids_.empty()) return menu_note(ui, pane, "No engines found");
        const auto& p = ui.palette();
        const float h = ui.touch() ? 46 : 38;
        const auto variant = EngineSound::variant_dir(variant_);
        tools_.draw(ui, {pane.x, pane.y, pane.w, h},
                    {{Previous, "-"}, {Engine, engine_name(engine_ids_[engine_sel_])}, {Next, "+"},
                     {Variant, variant, false, 87}, {View, EngineSound::view_name(engine_.view()), false, 90}});
        if (!engine_.loaded()) return;
        const UiRect meter{pane.x + 6, pane.y + h, pane.w - 12, std::max(0.0f, pane.h - h - 66)};
        const float cx = meter.x + meter.w * 0.23f, cy = meter.y + meter.h * 0.53f;
        const float rad = std::min(meter.w * 0.215f, meter.h * 0.49f);
        if (rad < 28) return;
        const float max_rpm = std::ceil((redline_ + 1000) / 1000) * 1000;
        SDL_Renderer* r = ui.renderer();
        auto angle = [&](float rpm) { return float(std::numbers::pi) * (1.25f - 1.5f * rpm / max_rpm); };
        for (int k = 0; k <= int(max_rpm / 500); ++k) {
            float rpm = k * 500.0f, a = angle(rpm);
            bool major = k % 2 == 0;
            Color c = rpm >= redline_ ? colors::kBad : colors::kText;
            SDL_SetRenderDrawColor(r, c.r, c.g, c.b, 255);
            float r0 = major ? rad - 10 : rad - 5;
            SDL_RenderLine(r, cx + r0 * std::cos(a), cy - r0 * std::sin(a), cx + rad * std::cos(a),
                           cy - rad * std::sin(a));
            if (major) {
                char num[12];
                std::snprintf(num, sizeof(num), "%d", k / 2);
                ui.text(cx + (rad - 20) * std::cos(a) - 4, cy - (rad - 20) * std::sin(a) - 4, num, c);
            }
        }
        for (int s = 0; s < 60; ++s) {
            float a0 = angle(max_rpm * s / 60), a1 = angle(max_rpm * (s + 1) / 60);
            SDL_RenderLine(r, cx + rad * std::cos(a0), cy - rad * std::sin(a0), cx + rad * std::cos(a1),
                           cy - rad * std::sin(a1));
        }
        float a = angle(rpm_);
        SDL_SetRenderDrawColor(r, colors::kAccent.r, colors::kAccent.g, colors::kAccent.b, 255);
        for (float d = -1; d <= 1; d += 0.5f)
            SDL_RenderLine(r, cx + d, cy + d, cx + (rad - 6) * std::cos(a) + d, cy - (rad - 6) * std::sin(a));
        ui.text(cx - 20, cy + 22, "x1000", colors::kDim);

        const float bx = meter.x + meter.w * 0.48f, bw = meter.right() - bx;
        const auto& st = engine_.state();
        const float top = meter.y + std::max(0.0f, (meter.h - 142) / 2);
        pedal_ = {bx, top, bw, 46};
        ui.fill(bx, top, bw, 46, p.panel);
        ui.label(inset({bx, top, bw, 30}, 8), "Throttle", 16, p.ink);
        ui.label(inset({bx, top, bw, 30}, 8), std::to_string(int(throttle_ * 100)) + "%", 15, p.bright, 1);
        ui.bar(bx, top + 33, bw, 8, throttle_, p.edge);
        for (int b = 0; b < 2; ++b) {
            const float y = top + 48 + b * 30;
            ui.label({bx, y, bw, 20}, b ? "Exhaust bank" : "Engine bank", 14, p.muted);
            ui.bar(bx, y + 21, bw, 5, st.level[b] / float(EngineSound::kMaxLevel), colors::kGood);
        }
        char line[80];
        std::snprintf(line, sizeof(line), "%.0f rpm   /   %.0f redline", rpm_, redline_);
        ui.label({bx, top + 109, bw, 24}, line, 15, p.ink);

        // Layers of each bank with their crossfade gains.
        const sound::EngineBank* banks[2] = {engine_.engine_bank(), engine_.exhaust_bank()};
        const char* names[2] = {"engine/", "exhaust/"};
        float y = meter.bottom() + 4;
        const float x0 = meter.x;
        for (int b = 0; b < 2; ++b, y += 26) {
            ui.text(x0, y, names[b], colors::kDim);
            if (!banks[b] || banks[b]->layers.empty()) continue;
            const auto& layers = banks[b]->layers;
            float lw = (meter.w - 70) / float(layers.size());
            for (size_t i = 0; i < layers.size(); ++i) {
                float lx = x0 + 70 + i * lw;
                float g = 0;
                for (int k = 0; k < 2; ++k)
                    if (st.bank[b].layer[k] == int(i)) g = st.bank[b].gain[k];
                ui.frame(lx, y, lw - 3, 10, colors::kDim);
                if (g > 0) ui.fill(lx + 1, y + 1, (lw - 5) * g, 8, colors::kGood);
                char rl[8];
                std::snprintf(rl, sizeof(rl), "%.1f", layers[i].base_rpm / 1000.0f);
                ui.text(lx, y + 12, rl, g > 0 ? colors::kText : colors::kDim);
            }
        }
    }

    bool loaded_ = false;
    std::string error_;
    std::vector<std::shared_ptr<sound::InstBank>> banks_;
    std::vector<Entry> entries_;
    std::vector<VoiceId> fx_voices_;
    std::string playing_;

    std::vector<int> engine_ids_;
    int engine_sel_ = 0;
    int variant_ = 0;
    EngineSound engine_;
    float idle_ = 800, redline_ = 7000, rpm_ = 800, throttle_ = 0;
    double limiter_ = 0;
};

} // namespace

GT3R_REGISTER_SCREEN(sound, "sound", "Sound test", "Play sound effects and rev engines with the Cross button.", 25,
                     [] { return std::make_unique<SoundScreen>(); });

} // namespace gt3r
