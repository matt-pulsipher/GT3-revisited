#include "app/mod_settings_editor.h"
#include "app/text_keyboard.h"
#include "base/config.h"
#include <SDL3/SDL_render.h>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace gt3r {
namespace {
using Kind = ModSetting::Kind;
struct Task {
    std::atomic<bool> done{false};
    bool saving = false, saved = false;
    ModSettings settings;
    std::vector<ModInfo> scanned;
    std::string error;
};
// Display shader identifiers as words while retaining their exact names on disk.
std::string setting_label(std::string_view key) {
    std::string out;
    for (size_t i = 0; i < key.size(); ++i) {
        unsigned char c = key[i];
        if (c == '_') {
            if (!out.empty() && out.back() != ' ') out += ' ';
            continue;
        }
        if (!out.empty() && std::isupper(c) && std::islower(u8(out.back()))) {
            out += ' ';
            if (i + 1 < key.size() && std::islower(u8(key[i + 1]))) c = std::tolower(c);
        }
        out += char(out.empty() ? std::toupper(c) : c);
    }
    return out.empty() ? std::string(key) : out;
}
std::string label_of(const ModSetting& f) {
    return f.label.empty() ? setting_label(f.name) : f.label;
}
} // namespace

struct ModSettingsEditor::State {
    SDL_Window* window;
    const Vfs* vfs;
    Host host;
    Storage storage;
    std::string folder, title, mods, key, serial, message, editing, description;
    std::vector<std::string> original;
    IniDocument config;
    bool browser = false, enabled = false, cancelling = false;
    std::shared_ptr<Task> task;
    ModSettings settings;
    TextKeyboard keyboard;
    TextKeyboard::Result typed = TextKeyboard::Result::None;
    MenuList list;
    UiRect save, reset, back, reject, accept;
    bool confirming = false, affirmative = false;
    MenuChoices choices;
    int sliding = -1;
    std::string restored;
    std::vector<MenuField::Place> places;
    // Permission is host-owned and never part of a package, reset or update.
    int permission = -1;
    bool approved = false, was_approved = false;
    std::string action, notice, digest, section;
    // Only for a mod with sounds: the row before the settings.
    bool has_sounds = false, muted = false, was_muted = false;
    int soundRow() const { return has_sounds ? firstField() - 1 : -1; }
    int firstField() const { return (permission == 1 ? 2 : 1) + has_sounds; }
    int count() const { return int(settings.fields.size()) + firstField(); }
    ~State() {
        if (task) storage.cancel();
        if (keyboard.is_open()) stop_text_input(window);
    }
    // Neither the game nor the screen is captured by a detached worker.
    void run(bool saving) {
        auto t = task = std::make_shared<Task>();
        t->saving = saving;
        if (saving) {
            restored.clear();
            t->settings = settings;
        }
        std::thread([t, storage = storage, mods = mods, config = config, key = key, serial = serial] {
            try {
                if (!t->saving)
                    t->settings = storage.read();
                else {
                    storage.write(t->settings);
                    t->saved = true;
                    t->scanned = Vfs::discover_mods(mods, &config, key, serial, true);
                }
            } catch (const std::exception& e) {
                t->error = e.what();
            }
            t->done = true;
        }).detach();
    }
    Result poll() {
        auto t = std::move(task);
        if (cancelling && !t->saved) return Result::Cancelled;
        if (!t->saved && !t->error.empty()) {
            message = t->error;
            return t->saving ? Result::Editing : Result::Failed;
        }
        if (!t->saving) {
            settings = std::move(t->settings);
            if (permission != 0) original.push_back(enabled ? "Enabled" : "Disabled");
            if (permission >= 0) original.push_back(approved ? "On" : "Off");
            if (has_sounds) original.push_back(muted ? "Off" : "On");
            for (const auto& field : settings.fields)
                original.push_back(field.display(field.value));
            return Result::Editing;
        }
        bool changedScript = false;
        if (approved != was_approved) {
            // Never approve a different script or permission set after a rescan.
            const auto* ext = host.overlays->find(folder);
            if (ext && ext->digest == digest && ext->section == section) {
                host.allow(*ext, approved);
                if (permission == 0) enabled = approved;
            } else {
                changedScript = true;
            }
        }
        if (muted != was_muted && host.mute)
            if (const auto* ext = host.overlays->find(folder); ext && ext->section == section) host.mute(*ext, muted);
        for (const auto& m : vfs->mods()) {
            if (m.id == folder && m.for_disc && m.enabled != enabled) {
                host.set_enabled(folder, enabled);
                break;
            }
        }
        for (auto& m : t->scanned)
            if (m.id == folder) m.enabled = enabled;
        if (host.rescan && !t->scanned.empty()) host.rescan(&t->scanned);
        message = t->error.empty() ? "Settings saved." : "Settings saved. Reopen Mods to refresh the list.";
        if (changedScript) message = "Settings saved. Script changed. Review its permissions again.";
        return Result::Saved;
    }
    void restoreValue() {
        const int i = list.selected;
        if (i < firstField() || i >= count()) return;
        auto& field = settings.fields[i - firstField()];
        const auto label = label_of(field);
        restored = field.at_default() ? label + " is already at its default."
                                      : label + " reset to " + field.display(field.default_value) + ". Save changes to apply.";
        field.value = field.default_value;
        message.clear();
    }
    void confirmReset(const MenuInput& m, const std::vector<MenuAction>& actions) {
        if (m.horizontal()) affirmative = m.horizontal() > 0;
        bool cancel = m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
        bool agree = false;
        if (m.pressed(PadButton::Cross)) {
            agree = affirmative;
            cancel = !affirmative;
        }
        for (const auto& a : actions) {
            if (a.kind == MenuAction::Kind::Back) cancel = true;
            if (a.kind != MenuAction::Kind::Click) continue;
            if (accept.contains(a.x, a.y))
                agree = true;
            else
                cancel = true;
        }
        if (!cancel && !agree) return;
        confirming = false;
        if (!cancel) {
            settings.reset();
            restored = "Settings reset. Save changes to apply.";
            message.clear();
        }
    }
    Result update(const MenuInput& m, const std::vector<MenuAction>& actions, double dt) {
        if (confirming) {
            confirmReset(m, actions);
            return Result::Editing;
        }
        if (choices.active()) {
            auto& field = settings.fields[list.selected - firstField()];
            const int result = choices.update(m, actions, dt);
            if (result == int(field.options.size()))
                restoreValue();
            else if (result >= 0)
                field.value = field.options[result];
            return Result::Editing;
        }
        if (keyboard.is_open()) {
            auto result = std::exchange(typed, TextKeyboard::Result::None);
            if (result == TextKeyboard::Result::None) result = keyboard.update(m, actions, editing);
            if (result != TextKeyboard::Result::None) {
                keyboard.close();
                stop_text_input(window);
                if (result == TextKeyboard::Result::Default) restoreValue();
                if (result == TextKeyboard::Result::Done) {
                    auto& field = settings.fields[list.selected - firstField()];
                    if (field.valid(editing))
                        field.value = editing;
                    else
                        message = field.kind == Kind::Slider ? "Enter a value in range using the specified step."
                                  : field.integer            ? "Enter a whole number."
                                                             : "Enter a finite number.";
                }
            }
            return Result::Editing;
        }
        bool leave = m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
        for (const auto& a : actions)
            if (a.kind == MenuAction::Kind::Back || (a.kind == MenuAction::Kind::Click && back.contains(a.x, a.y))) leave = true;
        if (task) {
            if (leave) {
                cancelling = true;
                storage.cancel();
            }
            return task->done ? poll() : Result::Editing;
        }
        if (leave) return Result::Cancelled;
        editInput(m, actions, dt);
        return Result::Editing;
    }
    void editInput(const MenuInput& m, const std::vector<MenuAction>& actions, double dt) {
        auto apply = [&] { run(true); };
        auto restore = [&] {
            list.cancel();
            confirming = true;
            affirmative = false;
            reject = accept = {};
        };
        if (m.pressed(PadButton::Start)) return apply();
        if (m.pressed(PadButton::Square)) return restore();
        if (m.pressed(PadButton::L2)) return restoreValue();
        int step = m.horizontal();
        bool slid = false;
        for (const auto& a : actions) {
            using Action = MenuAction::Kind;
            if (a.kind == Action::Press || a.kind == Action::DragEnd || a.kind == Action::Click) sliding = -1;
            if (a.kind == Action::Drag || a.kind == Action::Click) {
                const bool tap = a.kind == Action::Click;
                for (const auto& p : places) {
                    if (p.track.w <= 0) continue;
                    if (sliding < 0) {
                        float x = tap ? a.x : a.sx, y = tap ? a.y : a.sy;
                        if (list.at(x, y) != p.row || !p.track.contains(x, y)) continue;
                        if (!tap && std::abs(a.x - x) <= std::abs(a.y - y)) continue;
                        if (!tap) sliding = p.row;
                    } else if (sliding != p.row)
                        continue;
                    list.cancel();
                    list.selected = p.row;
                    settings.fields[p.row - firstField()].slide((a.x - p.track.x) / p.track.w);
                    restored.clear();
                    message.clear();
                    slid = true;
                    break;
                }
            }
            if (a.kind != Action::Click) continue;
            if (save.contains(a.x, a.y)) return apply();
            if (reset.contains(a.x, a.y)) return restore();
            for (const auto& p : places) {
                if (list.at(a.x, a.y) != p.row) continue;
                if (p.back.contains(a.x, a.y)) step = -1;
                if (p.forward.contains(a.x, a.y)) step = 1;
            }
        }
        if (slid) return;
        const int previous = list.selected;
        int click = list.update(m, actions, dt, count() + 2);
        if (previous != list.selected) restored.clear();
        if (click < 0 && !m.horizontal()) return;
        message.clear();
        restored.clear();
        int i = list.selected;
        if (i == count() + 1) {
            if (click >= 0) restore();
            return;
        }
        if (i == count()) {
            if (click >= 0) apply();
            return;
        }
        if (i == permission) {
            if (!digest.empty()) approved = step ? step > 0 : !approved;
            return;
        }
        if (i == soundRow()) {
            muted = step ? step < 0 : !muted;
            return;
        }
        if (!i) {
            enabled = step ? step > 0 : !enabled;
            return;
        }
        auto& field = settings.fields[i - firstField()];
        if (field.kind == Kind::Toggle) {
            field.value = (step ? step > 0 : field.value != "on") ? "on" : "off";
            return;
        }
        if (field.kind == Kind::Choice) {
            const int index = int(std::find(field.options.begin(), field.options.end(), field.value) - field.options.begin());
            if (step) {
                field.value = field.options[std::clamp(index + step, 0, int(field.options.size()) - 1)];
            } else {
                auto options = field.options;
                options.push_back("Reset to default");
                choices.open(label_of(field), std::move(options), index);
            }
            return;
        }
        if (!step) {
            editing = field.value;
            keyboard.open(label_of(field), "Set", false, TextKeyboard::Layout::Setting);
            start_text_input(window, true);
            return;
        }
        double value = std::strtod(field.value.c_str(), nullptr);
        if (field.kind == Kind::Slider) {
            field.slide((value - field.minimum + step * field.step) / (field.maximum - field.minimum));
            return;
        }
        // Explicit 0/1 descriptions are common for shader options like lens selection.
        if (!field.integer && (value == 0 || value == 1) && field.note.starts_with("0 =") &&
            field.note.find("1 =") != std::string::npos) {
            field.value = step > 0 ? "1" : "0";
            return;
        }
        const double unit = field.integer || std::abs(value) >= 10 ? 1 : .05;
        char text[64];
        std::snprintf(text, sizeof(text), field.integer ? "%.0f" : "%.7g", value + step * unit);
        if (field.valid(text)) field.value = text;
    }
    void draw(Ui& ui, SDL_Texture* pic) {
        auto& p = ui.palette();
        menu_header(ui, "Mod settings", browser ? "GameBanana" : "Mods", &back, "Cancel");
        if (keyboard.is_open()) return keyboard.draw(ui, editing);
        auto area = menu_body(ui);
        if (task) {
            ui.label(area,
                     cancelling     ? "Cancelling..."
                     : task->saving ? "Saving settings..."
                                    : "Reading mod settings...",
                     20, p.ink, .5f);
            ui.footer("{Triangle} Cancel");
            return;
        }
        if (!message.empty()) area = menu_message(ui, area, message, true);
        UiRect left{area.x, area.y, area.w * .57f, area.h};
        UiRect right{left.right(), area.y, area.w - left.w, area.h};
        ui.fill(right.x, right.y, right.w, right.h, p.panel);
        // Keep both actions reachable without scrolling through a long list of parameters.
        float h = ui.touch() ? 54 : 46;
        reset = {left.x + 7, left.bottom() - h, (left.w - 21) * .5f, h};
        save = {reset.right() + 7, reset.y, reset.w, h};
        left.h -= h;
        int chosen = list.selected;
        menu_button(ui, reset, "Reset all to defaults", chosen == count() + 1);
        menu_button(ui, save, "Save changes", chosen == count());
        places.clear();
        list.draw(
            ui, left, count(),
            [&](int i, UiRect box, bool selected, bool pressed) {
                selected = selected && chosen < count();
                using Style = MenuField::Style;
                if (i == permission) {
                    MenuField access{Style::Switch, action, digest.empty() ? "Unavailable" : approved ? "On" : "Off"};
                    access.fraction = approved ? 1 : 0;
                    access.draw(ui, box, selected, pressed, i, false);
                } else if (i == soundRow()) {
                    MenuField sound{Style::Switch, "Play sounds", muted ? "Off" : "On"};
                    sound.fraction = muted ? 0 : 1;
                    sound.draw(ui, box, selected, pressed, i, false);
                } else if (!i) {
                    MenuField status{Style::Switch, "Status", enabled ? "Enabled" : "Disabled"};
                    status.fraction = enabled ? 1 : 0;
                    status.draw(ui, box, selected, pressed, i, false);
                } else {
                    auto& field = settings.fields[i - firstField()];
                    auto label = label_of(field);
                    auto value = field.display(field.value);
                    auto style = Style::Choice;
                    if (field.kind == Kind::Toggle) style = Style::Switch;
                    if (field.kind == Kind::Slider) style = Style::Slider;
                    MenuField item{style, label, value};
                    item.steps = field.kind == Kind::Number || field.kind == Kind::Slider;
                    if (style == Style::Slider)
                        item.fraction =
                            float((std::strtod(field.value.c_str(), nullptr) - field.minimum) / (field.maximum - field.minimum));
                    if (style == Style::Switch) item.fraction = field.value == "on" ? 1 : 0;
                    const bool changed = !field.at_default();
                    item.value_color = changed ? colors::kAccent : p.ink;
                    auto hit = item.draw(ui, box, selected, pressed, i, false);
                    if (changed) ui.fill_circle(hit.value.x, box.y + box.h * .5f, 3, colors::kAccent);
                    places.push_back(hit);
                }
            },
            false, h);
        list.selected = chosen;
        auto box = inset(right, 15, 10);
        float y = box.y;
        if (chosen == permission) pic = nullptr;
        if (pic && box.h > 235) {
            float scale = std::min(box.w / pic->w, (box.h - 160) / pic->h);
            SDL_FRect dest{box.x + (box.w - pic->w * scale) * .5f, y, pic->w * scale, pic->h * scale};
            SDL_RenderTexture(ui.renderer(), pic, nullptr, &dest);
            y += dest.h + 8;
        }
        ui.label({box.x, y, box.w, 29}, title, 21, p.ink, 0, FontFace::Title);
        ui.label({box.x, y + 29, box.w, 22}, "mods/" + folder, 15, p.muted);
        y += 62;
        if (!pic && chosen < count() && box.bottom() - y > 105) {
            ui.fill(box.x, y, box.w, 1, p.line);
            const auto label = chosen == permission   ? action
                               : chosen == soundRow() ? std::string("Play sounds")
                               : chosen               ? label_of(settings.fields[chosen - firstField()])
                                                      : std::string("Status");
            ui.label({box.x, y + 10, box.w, 25}, label, 18, p.ink, 0, FontFace::Title);
            ui.label({box.x, y + 36, box.w, 22}, "Saved value   " + original[chosen], 16, p.edge);
            y += 62;
            if (chosen >= firstField()) {
                ui.label({box.x, y, box.w, 22},
                         "Default value   " + settings.fields[chosen - firstField()].display(settings.fields[chosen - firstField()].default_value), 16,
                         p.muted);
                y += 26;
            }
        }
        std::string help;
        if (!restored.empty())
            help = restored;
        else if (chosen == count() + 1)
            help = "Restore this mod's settings to their defaults. Status stays as selected.";
        else if (chosen == count())
            help = "Save these settings and return to the previous page.";
        else if (chosen == permission)
            help = notice;
        else if (chosen == soundRow())
            help = "Turn off to silence this mod. It applies to this disc.";
        else if (!chosen)
            help = "Status and script approval apply to this disc. Other settings apply to all discs in this profile.";
        else if (chosen == firstField())
            help = "Higher priority wins when two mods replace the same file.";
        else {
            const auto& field = settings.fields[chosen - firstField()];
            help = field.note;
            if (field.kind == Kind::Slider) {
                char range[104];
                std::snprintf(range, sizeof(range), "%.8g to %.8g, step %.8g. ", field.minimum, field.maximum, field.step);
                help = range + help;
            }
            if (help.empty())
                help = field.custom() ? "Select to change this setting."
                                      : "Select the value to enter an exact number, or use the minus and plus buttons.";
        }
        for (auto& line : Ui::wrap(help, box.w * Ui::kBodyEm / 16)) {
            if (y + 21 > box.bottom()) break;
            ui.label({box.x, y, box.w, 21}, line, 16, restored.empty() ? p.ink : p.edge);
            y += 21;
        }
        if (!pic && !description.empty() && box.bottom() - y > 83) {
            y += 15;
            ui.fill(box.x, y, box.w, 1, p.line);
            y += 12;
            for (auto& line : Ui::wrap(description, box.w * Ui::kBodyEm / 16)) {
                if (y + 21 > box.bottom()) break;
                ui.label({box.x, y, box.w, 21}, line, 16, p.muted);
                y += 21;
            }
        }
        if (confirming) {
            const std::array<std::string, 2> lines{"Replace all setting values for this mod? Status stays as selected.",
                                                   "Nothing is saved until you choose Save changes."};
            menu_dialog(ui, "Reset all to defaults?", lines, "Cancel", "Reset all", affirmative, reject, accept);
            ui.footer("{Left} {Right} Choose   {Cross} Select   {Triangle} Cancel");
        } else if (choices.active()) {
            choices.draw(ui);
            ui.footer("{Cross} Select   {Triangle} Cancel");
        } else if (chosen >= firstField() && chosen < count())
            ui.footer("{Left} {Right} Adjust   {Cross} Edit   {L2} Reset value   {Square} Reset all   {Start} Save   {Triangle} "
                      "Cancel");
        else
            ui.footer("{Cross} Select   {Square} Reset all   {Start} Save   {Triangle} Cancel");
    }
};
ModSettingsEditor::ModSettingsEditor() = default;
ModSettingsEditor::~ModSettingsEditor() = default;
void ModSettingsEditor::open(SDL_Window* window, std::string mods, const Vfs& vfs, const IniDocument& config, const ModInfo& mod,
                             Host host, Storage storage, std::string title) {
    if (active() || !mod.for_disc) return;
    message.clear();
    folder = mod.id;
    state_ = std::make_unique<State>();
    auto& s = *state_;
    s.window = window;
    s.vfs = &vfs;
    s.host = std::move(host);
    s.folder = folder;
    if (title.empty()) title = mod.version.empty() ? mod.name : mod.name + "  v" + mod.version;
    s.title = std::move(title);
    s.description = mod.description.substr(0, 1024);
    s.enabled = mod.enabled;
    if (s.host.overlays && s.host.allow) {
        if (const auto* ext = s.host.overlays->find(folder)) {
            s.permission = overlay::standalone(mod) ? 0 : 1;
            s.digest = ext->digest;
            s.section = ext->section;
            s.action = overlay::menu_labels(*ext).action;
            s.has_sounds = !ext->sounds.empty();
            s.muted = s.was_muted = ext->muted;
            s.approved = s.was_approved = ext->approved && (s.permission != 0 || mod.enabled);
            s.notice = std::string(overlay::trust_notice) + " " + ext->permissions();
            if (!ext->error.empty()) s.notice = ext->error + " " + s.notice;
        }
    }
    s.mods = mods;
    s.key = vfs.disc_key();
    if (vfs.base()) s.serial = vfs.base()->serial();
    s.config = config;
    s.browser = bool(storage.read);
    if (!s.browser) {
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        storage.read = [mods, id = folder] { return read_mod_settings(mods, id); };
        storage.write = [mods, id = folder, cancel](const auto& edit) { save_mod_settings(mods, id, edit, *cancel); };
        storage.cancel = [cancel] { *cancel = true; };
    }
    s.storage = std::move(storage);
    s.run(false);
}
bool ModSettingsEditor::busy() const {
    return state_ && state_->task;
}
bool ModSettingsEditor::clickable(float x, float y) const {
    auto& s = *state_;
    if (s.confirming) return s.reject.contains(x, y) || s.accept.contains(x, y);
    if (s.choices.active()) return s.choices.clickable(x, y);
    if (s.keyboard.is_open()) return s.keyboard.clickable(x, y);
    return s.back.contains(x, y) || (!busy() && (s.list.at(x, y) >= 0 || s.save.contains(x, y) || s.reset.contains(x, y)));
}
void ModSettingsEditor::cancel_contact() {
    if (state_) {
        state_->list.cancel();
        state_->sliding = -1;
    }
}
void ModSettingsEditor::event(const SDL_Event& e) {
    auto& s = *state_;
    if (s.keyboard.is_open() && s.typed == TextKeyboard::Result::None) s.typed = text_field_event(e, s.editing, false);
}
ModSettingsEditor::Result ModSettingsEditor::update(const MenuInput& m, const std::vector<MenuAction>& actions, double dt) {
    auto result = state_->update(m, actions, dt);
    if (result != Result::Editing) {
        if (result != Result::Cancelled) message = std::move(state_->message);
        state_.reset();
    }
    return result;
}
void ModSettingsEditor::draw(Ui& ui, SDL_Texture* pic) {
    state_->draw(ui, pic);
}
} // namespace gt3r
