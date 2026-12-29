#include "app/mod_browser.h"
#include "app/text_keyboard.h"
#include "base/config.h"
#include "vfs/gamebanana_install.h"
#include <SDL3/SDL_misc.h>
#include <SDL3/SDL_render.h>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <thread>

namespace gt3r {
namespace {
using namespace gb;
constexpr int per_page = 8;
const char* sorts[] = {"Popular", "Newly added", "Recently updated"};
enum Action {
    Listing,
    Details,
    Check,
    Download,
    Install,
    PictureFetch,
    Search,
    Order,
    Link,
    Slide,
    Configure,
    Save,
    Toggle,
    Local
};
struct Row {
    Action action;
    std::string label, value;
    int index = 0;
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
struct Session {
    int game;
    std::string data;
    IniDocument config;
    std::string key, serial;
    Client client;
    std::mutex access;
    Session(int g, std::string dir, Transport fetch) : game(g), data(std::move(dir)), client(g, std::move(fetch)) {}
};
struct Task : Job {
    Action action;
    std::vector<ModInfo> scanned;
    std::atomic<bool> done{false};
    std::string error, url, message;
    std::string folder;
    bool enable = false;
    Settings settings;
    Installed expected;
    std::vector<Mod> catalog;
    std::vector<Category> categories;
    Inventory installed;
    std::set<int> updates;
    Mod detail;
    std::shared_ptr<Preview> preview;
    std::shared_ptr<Picture> image;
};
std::string byline(const Mod& m) {
    auto s = m.author;
    if (!m.version.empty()) s += "   v" + m.version;
    if (m.downloads >= 0) s += "   " + std::to_string(m.downloads) + " downloads";
    return s;
}
std::string size_label(int size) {
    if (size < 1024) return std::to_string(size) + " B";
    if (size < (1 << 20)) return std::to_string((size + 1023) / 1024) + " KiB";
    return std::to_string(size >> 20) + " MiB";
}
void dispose(std::shared_ptr<Preview> preview) {
    if (preview) std::thread([p = std::move(preview)]() mutable { p.reset(); }).detach();
}
} // namespace

struct ModBrowser::State {
    std::shared_ptr<Session> session;
    SDL_Window* window;
    // Only the menu thread accesses the game. Workers receive snapshots.
    Host host;
    const Vfs* vfs = nullptr;
    MenuList list;
    MenuScroll scroll, question;
    TextKeyboard keyboard;
    TextKeyboard::Result typed = TextKeyboard::Result::None;
    UiRect back, cancel, accept;
    std::string query, editing, message, texture_url;
    std::vector<Category> categories{{0, 0, 0, "All mods"}};
    int category = 0;
    MenuList sections;
    MenuScroll cards;
    bool sidebar = false, follow = true;
    int columns = 1, hover = -1;
    static constexpr int firstCard = 4;
    UiRect controls[firstCard]{}, clearSearch{}, previous{}, next{};
    float columnWidth = 0;
    using Texture = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;
    // Keep only textures on this page. A single worker streams visible thumbnails
    // in reading order. Texture creation and destruction stay on the SDL thread.
    std::map<std::string, Texture> thumbnails;
    std::string pendingUrl;
    std::shared_ptr<Picture> pendingThumb;
    std::vector<Mod> catalog, results;
    Inventory installed;
    std::set<int> updates;
    Mod detail;
    std::vector<Row> rows;
    int page = 0, slide = 0, saved = 0, order = 0;
    bool reading = false, affirmative = false, failed = false;
    std::shared_ptr<Task> task;
    std::shared_ptr<Preview> preview;
    Texture texture{nullptr, SDL_DestroyTexture};
    std::shared_ptr<Picture> image;
    Row retry{};
    ~State() {
        if (task) task->cancel = true;
        if (keyboard.is_open()) stop_text_input(window);
        dispose(std::move(preview));
    }
    bool busy() const { return task && task->action != PictureFetch; }
    const ModInfo* local(const std::string& folder) const {
        if (vfs && host.set_enabled)
            for (const auto& mod : vfs->mods())
                if (mod.id == folder) return &mod;
        return nullptr;
    }
    const ModInfo* shortcut(int id) const {
        auto it = installed.find(id);
        if (it == installed.end() || !it->second.file || !it->second.conflict.empty() || it->second.paths.size() != 1)
            return nullptr;
        auto* mod = local(it->second.paths.begin()->first);
        return mod && mod->for_disc ? mod : nullptr;
    }
    std::string status(int id) const {
        auto i = installed.find(id);
        if (i == installed.end()) return {};
        if (!i->second.conflict.empty()) return i->second.file ? "Conflict" : "Possible external install";
        std::string state = "Installed";
        if (auto* mod = shortcut(id)) state = mod->enabled ? "Enabled" : "Disabled";
        if (updates.count(id)) return state + "   Update available";
        return i->second.version.empty() ? state : state + " v" + i->second.version;
    }
    struct Editor {
        Row source;
        Settings settings;
        bool enabled;
        MenuList list;
        UiRect save;
        std::vector<MenuField::Place> places;
        int count() const { return int(settings.fields.size()) + 1; }
    };
    std::optional<Editor> editor;

    void editInput(const MenuInput& m, const std::vector<MenuAction>& actions, double dt, bool leave) {
        auto& e = *editor;
        if (leave) {
            message.clear();
            editor.reset();
            return;
        }
        auto apply = [&] { launch({Save, e.source.label, {}, e.source.index}); };
        if (m.pressed(PadButton::Start)) return apply();
        int step = m.horizontal();
        for (const auto& a : actions) {
            if (a.kind != MenuAction::Kind::Click) continue;
            if (e.save.contains(a.x, a.y)) return apply();
            for (const auto& p : e.places) {
                if (e.list.at(a.x, a.y) != p.row) continue;
                if (p.back.contains(a.x, a.y)) step = -1;
                if (p.forward.contains(a.x, a.y)) step = 1;
            }
        }
        int click = e.list.update(m, actions, dt, e.count() + 1);
        if (click < 0 && !m.horizontal()) return;
        message.clear();
        int i = e.list.selected;
        if (i == e.count()) {
            if (click >= 0) apply();
            return;
        }
        if (!i) {
            e.enabled = step ? step > 0 : !e.enabled;
            return;
        }
        auto& field = e.settings.fields[i - 1];
        if (!step) {
            editing = field.value;
            keyboard.open(setting_label(field.name), "Set", false);
            start_text_input(window, true);
            return;
        }
        double value = std::strtod(field.value.c_str(), nullptr);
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
    void drawEditor(Ui& ui, UiRect area) {
        auto& e = *editor;
        auto& p = ui.palette();
        const auto& mod = detail.id ? detail : results[e.source.index];
        UiRect left{area.x, area.y, area.w * .57f, area.h};
        UiRect right{left.right(), area.y, area.w - left.w, area.h};
        ui.fill(right.x, right.y, right.w, right.h, p.panel);
        // Keep Save reachable without scrolling through a long list of parameters.
        float h = ui.touch() ? 54 : 46;
        e.save = {left.x + 7, left.bottom() - h, left.w - 14, h};
        left.h -= h;
        int chosen = e.list.selected;
        menu_button(ui, e.save, "Save changes", chosen == e.count());
        e.places.clear();
        e.list.draw(
            ui, left, e.count(),
            [&](int i, UiRect box, bool selected, bool pressed) {
                selected = selected && chosen != e.count();
                using Style = MenuField::Style;
                if (!i) {
                    MenuField status{Style::Switch, "Status", e.enabled ? "Enabled" : "Disabled"};
                    status.fraction = e.enabled ? 1 : 0;
                    status.draw(ui, box, selected, pressed, i, false);
                } else {
                    auto& field = e.settings.fields[i - 1];
                    auto label = setting_label(field.name);
                    MenuField item{Style::Choice, label, field.value};
                    item.steps = true;
                    e.places.push_back(item.draw(ui, box, selected, pressed, i, false));
                }
            },
            false, h);
        e.list.selected = chosen;
        auto box = inset(right, 15, 10);
        float y = box.y;
        SDL_Texture* pic = detail.id && texture ? texture.get() : nullptr;
        if (!pic && !mod.images.empty()) {
            auto found = thumbnails.find(mod.images.front());
            if (found != thumbnails.end()) pic = found->second.get();
        }
        if (pic && box.h > 235) {
            float scale = std::min(box.w / pic->w, (box.h - 160) / pic->h);
            SDL_FRect dest{box.x + (box.w - pic->w * scale) * .5f, y, pic->w * scale, pic->h * scale};
            SDL_RenderTexture(ui.renderer(), pic, nullptr, &dest);
            y += dest.h + 8;
        }
        ui.label({box.x, y, box.w, 29}, mod.name, 21, p.ink, 0, FontFace::Title);
        ui.label({box.x, y + 29, box.w, 22}, "mods/" + e.source.label, 15, p.muted);
        y += 62;
        std::string help;
        if (chosen == e.count())
            help = "Save these settings and return to the browser.";
        else if (!chosen)
            help = "Status applies to this disc. Priority and shader values apply to all discs in this profile.";
        else if (chosen == 1)
            help = "Higher priority wins when two mods replace the same file.";
        else {
            const auto& field = e.settings.fields[chosen - 1];
            help =
                field.note.empty() ? "Select the value to enter an exact number, or use the minus and plus buttons." : field.note;
        }
        for (auto& line : Ui::wrap(help, box.w * Ui::kBodyEm / 16)) {
            if (y + 21 > box.bottom()) break;
            ui.label({box.x, y, box.w, 21}, line, 16, p.ink);
            y += 21;
        }
        ui.footer("{Left} {Right} Adjust   {Cross} Select   {Start} Save   {Triangle} Cancel");
    }
    void build(int focus = 0) {
        rows.clear();
        reading = false;
        scroll = {};
        if (detail.id) {
            auto it = installed.find(detail.id);
            if (it != installed.end() && it->second.file && it->second.conflict.empty()) {
                for (const auto& [folder, hash] : it->second.paths) {
                    auto* mod = local(folder);
                    if (mod)
                        rows.push_back({Configure, folder,
                                        !mod->for_disc ? "Other disc"
                                        : mod->enabled ? "Enabled"
                                                       : "Disabled"});
                }
            }
            rows.push_back({Link, "Open on GameBanana", "Submission"});
            if (detail.images.size() > 1)
                rows.push_back(
                    {Slide, "Next screenshot", std::to_string(slide + 1) + " / " + std::to_string(detail.images.size())});
            for (size_t i = 0; i < detail.files.size(); ++i) {
                auto& f = detail.files[i];
                auto label = f.name + "   " + size_label(f.size);
                if (!f.version.empty()) label += "   v" + f.version;
                std::string action = f.blocked.empty() ? "Download & review" : f.blocked;
                if (it != installed.end() && it->second.file == f.id) action = "Installed";
                rows.push_back({Download, label, action, int(i)});
            }
            if (detail.files.empty()) message = "No files available. See the submission.";
        } else {
            results = filter(catalog, Sort(order), query, category);
            page = std::clamp(page, 0, std::max(0, (int(results.size()) - 1) / per_page));
            rows.push_back({Search, "Search", query});
            rows.push_back({Order, sorts[order], ""});
            rows.push_back({Check, "Check for updates", ""});
            rows.push_back({Listing, failed ? "Retry" : "Refresh", ""});
            for (int i = page * per_page; i < std::min((page + 1) * per_page, int(results.size())); ++i)
                rows.push_back({Details, results[i].name, status(results[i].id), i});
            if (failed)
                focus = firstCard - 1;
            else if (focus >= firstCard && results.empty())
                focus = 0;
            follow = true;
            hover = -1;
            std::erase_if(thumbnails, [&](const auto& item) { return !onPage(item.first); });
        }
        if (failed && detail.id) rows.insert(rows.begin(), {retry.action, "Retry", "", retry.index});
        list.reset(std::clamp(focus, 0, int(rows.size()) - 1));
    }
    void launch(Row row, std::string url = {}) {
        if (task) task->cancel = true;
        if (row.action != PictureFetch) {
            message.clear();
            failed = false;
            retry = row;
        }
        auto t = task = std::make_shared<Task>();
        t->action = row.action;
        t->url = std::move(url);
        if (row.action == Install) t->preview = std::move(preview);
        if (row.action == Check) t->catalog = catalog;
        if (row.action == Download) t->detail = detail;
        if (row.action == Toggle || row.action == Configure || row.action == Save) {
            t->detail = detail.id ? detail : results[row.index];
            t->folder = row.label;
            t->expected = installed.at(t->detail.id);
            if (row.action == Save) {
                t->settings = editor->settings;
                t->enable = editor->enabled;
            } else if (row.action == Toggle)
                t->enable = !local(t->folder)->enabled;
        }
        const int id = row.action == Details ? results[row.index].id : 0;
        std::thread([s = session, t, id, index = row.index] {
            try {
                if (t->action == Local) {
                    t->scanned = Vfs::discover_mods(s->data + "mods", &s->config, s->key, s->serial, true);
                    t->done = true;
                    return;
                }
                std::lock_guard lock(s->access);
                t->check();
                switch (t->action) {
                case Listing:
                    t->catalog = s->client.catalog(*t, true);
                    try {
                        t->categories = s->client.categories(*t, true);
                    } catch (const std::exception&) {
                        t->check();
                        t->message = "Category list unavailable. Showing categories from mods. Refresh to retry.";
                    }
                    t->categories = organize_categories(t->catalog, std::move(t->categories));
                    t->installed = inventory(*t, s->data, s->game, t->catalog);
                    break;
                case Check: {
                    t->installed = inventory(*t, s->data, s->game, t->catalog);
                    t->progress.total = t->installed.size();
                    int checked = 0, errors = 0;
                    for (auto& [key, local] : t->installed) {
                        t->check();
                        if (local.file) {
                            try {
                                auto m = s->client.detail(*t, key, true);
                                if (newer(m, local.file, local.added)) t->updates.insert(key);
                                ++checked;
                            } catch (const std::exception&) {
                                t->check();
                                ++errors;
                            }
                        }
                        ++t->progress.done;
                    }
                    t->message = std::to_string(checked) + " checked, " + std::to_string(t->updates.size()) + " with newer files";
                    if (errors) t->message += ", " + std::to_string(errors) + " unavailable. Try again.";
                    break;
                }
                case Details:
                    t->detail = s->client.detail(*t, id);
                    t->installed = inventory(*t, s->data, s->game, {t->detail});
                    break;
                case PictureFetch:
                    t->image = s->client.picture(*t, t->url);
                    break;
                case Configure:
                    t->settings = read_settings(*t, s->data, s->game, t->detail, t->expected, t->folder);
                    break;
                case Save:
                    save_settings(*t, s->data, s->game, t->detail, t->expected, t->folder, t->settings);
                    t->message = "Settings saved.";
                    try {
                        t->scanned = Vfs::discover_mods(s->data + "mods", &s->config, s->key, s->serial, true);
                    } catch (const std::exception&) {
                        t->message = "Settings saved. Return to Mods to refresh the list.";
                    }
                    break;
                case Toggle:
                    t->installed = inventory(*t, s->data, s->game, {t->detail});
                    break;
                case Download:
                    t->preview = prepare(*t, s->client, s->data, t->detail, t->detail.files[index]);
                    break;
                case Install:
                    t->installed[t->preview->mod.id] = commit(*t, s->data, *t->preview);
                    t->message = "Installed.";
                    try {
                        t->scanned = Vfs::discover_mods(s->data + "mods", &s->config, s->key, s->serial, true);
                    } catch (const std::exception&) {
                        t->message = "Installed. Return to Mods to refresh the list.";
                    }
                    break;
                default:
                    break;
                }
            } catch (const std::exception& e) {
                t->error = e.what();
            }
            t->done = true;
        }).detach();
    }
    void setEnabled(const Task& t) {
        host.set_enabled(t.folder, t.enable);
        session->config.set(vfs->mods_section(), t.folder, t.enable ? "on" : "off");
    }
    void poll() {
        auto t = std::move(task);
        if (t->action == PictureFetch) {
            if (!detail.id) {
                pendingUrl = t->url;
                pendingThumb = std::move(t->image);
                return;
            }
            texture_url = t->url;
            image = t->image;
            texture.reset();
            return;
        }
        if (t->action == Configure || t->action == Save) {
            if (t->cancel && t->message.empty()) {
                message = "Cancelled.";
                return;
            }
            if (!t->error.empty()) {
                message = t->error;
                return;
            }
            auto* mod = local(t->folder);
            if (!mod || !mod->for_disc) {
                message = "Check this installation in Mods.";
                editor.reset();
                return;
            }
            if (t->action == Configure) {
                editor.emplace(Editor{retry, std::move(t->settings), mod->enabled, {}, {}, {}});
                return;
            }
            if (mod->enabled != t->enable) setEnabled(*t);
            for (auto& item : t->scanned)
                if (item.id == t->folder) item.enabled = t->enable;
            if (host.rescan && !t->scanned.empty()) host.rescan(&t->scanned);
            editor.reset();
            message = t->message;
            return build(list.selected);
        }
        if (t->cancel && t->message.empty()) {
            message = "Cancelled.";
            dispose(std::move(t->preview));
            build(detail.id ? 0 : saved);
            return;
        }
        if (t->action == Toggle) {
            // Recheck the exact receipt and folder contents before changing the disc preference.
            const int id = t->detail.id;
            auto before = installed.find(id), now = t->installed.find(id);
            auto* mod = local(t->folder);
            if (before == installed.end() || now == t->installed.end() || now->second.file != before->second.file ||
                !now->second.conflict.empty() || now->second.paths != before->second.paths ||
                !now->second.paths.count(t->folder) || !mod || !mod->for_disc || mod->enabled == t->enable) {
                installed.erase(id);
                installed.merge(t->installed);
                message = t->error.empty() ? "Installation changed. Check the folder in Mods." : t->error;
            } else {
                setEnabled(*t);
            }
            return build(list.selected);
        }
        if (!t->error.empty()) {
            failed = true;
            message = t->error;
            if (t->action == Install) {
                retry.action = Download;
                dispose(std::move(t->preview));
            }
            build();
            return;
        }
        message = t->message;
        switch (t->action) {
        case Listing:
            catalog = std::move(t->catalog);
            installed = std::move(t->installed);
            categories = std::move(t->categories);
            if (category < 0 || std::none_of(categories.begin(), categories.end(), [&](auto& c) { return c.id == category; }))
                category = 0;
            sections.reset(categoryIndex());
            thumbnails.clear();
            pendingThumb.reset();
            pendingUrl.clear();
            build(firstCard);
            break;
        case Check:
            installed = std::move(t->installed);
            updates = std::move(t->updates);
            build(2);
            break;
        case Details:
            detail = std::move(t->detail);
            installed.erase(detail.id);
            installed.merge(t->installed);
            slide = 0;
            build(installed.count(detail.id) || detail.files.empty() ? 0 : detail.images.size() > 1 ? 2 : 1);
            break;
        case Download:
            preview = std::move(t->preview);
            affirmative = false;
            question = {};
            break;
        case Install: {
            installed[detail.id] = std::move(t->installed.at(detail.id));
            if (host.rescan && !t->scanned.empty()) host.rescan(&t->scanned);
            updates.erase(detail.id);
            dispose(std::move(t->preview));
            build();
            break;
        }
        default:
            break;
        }
    }
    void activate(Row row) {
        if (failed && list.selected == (detail.id ? 0 : firstCard - 1)) return launch(retry);
        if (failed) {
            failed = false;
            build(list.selected - (detail.id ? 1 : 0));
        }
        message.clear();
        switch (row.action) {
        case Configure:
        case Toggle: {
            auto* mod = local(row.label);
            if (!mod || !mod->for_disc) {
                message = "This mod is for another disc.";
                return;
            }
            break;
        }
        case Search:
            editing = query;
            keyboard.open("Search GameBanana", "Search", false);
            start_text_input(window, true);
            return;
        case Order:
            order = (order + 1) % 3;
            cards.jump(0);
            page = 0;
            return build(1);
        case Slide:
            slide = (slide + 1) % int(detail.images.size());
            return build(list.selected);
        case Link:
            if (!SDL_OpenURL(detail.page().c_str())) message = detail.page();
            return;
        case Download:
            if (row.value == "Installed" || !detail.files[row.index].blocked.empty()) {
                message = row.value + ". See the submission.";
                return;
            }
            break;
        case Details:
            saved = list.selected;
            break;
        default:
            break;
        }
        launch(row);
    }
    bool update(const MenuInput& m, const std::vector<MenuAction>& a, double dt) {
        if (task && task->done) {
            if (task->action == Local && task->error.empty()) return true;
            bool swallow = busy();
            poll();
            if (swallow) return false;
        }
        if (keyboard.is_open()) {
            auto result = std::exchange(typed, TextKeyboard::Result::None);
            if (result == TextKeyboard::Result::None) result = keyboard.update(m, a, editing);
            if (result != TextKeyboard::Result::None) {
                keyboard.close();
                stop_text_input(window);
                if (editor) {
                    if (result == TextKeyboard::Result::Done) {
                        auto& field = editor->settings.fields[editor->list.selected - 1];
                        if (field.valid(editing))
                            field.value = editing;
                        else
                            message = field.integer ? "Enter a whole number." : "Enter a finite number.";
                    }
                    return false;
                }
                if (result == TextKeyboard::Result::Done) {
                    query = editing;
                    cards.jump(0);
                    page = 0;
                }
                build(0);
            }
            return false;
        }
        bool leave = m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
        for (auto& p : a)
            if (p.kind == MenuAction::Kind::Back || (p.kind == MenuAction::Kind::Click && back.contains(p.x, p.y))) leave = true;
        if (busy()) {
            if (task->action != Local && leave) task->cancel = true;
            return false;
        }
        if (editor) {
            editInput(m, a, dt, leave);
            return false;
        }
        if (preview) {
            bool agree = false;
            question.tick(dt);
            if (m.vertical()) question.jump(question.offset() + m.vertical() * 36);
            if (m.horizontal()) affirmative = m.horizontal() > 0;
            for (auto& p : a) {
                if (question.input(p) || p.kind != MenuAction::Kind::Click) continue;
                if (cancel.contains(p.x, p.y)) leave = true;
                if (accept.contains(p.x, p.y)) agree = true;
            }
            if (m.pressed(PadButton::Cross)) {
                agree = affirmative;
                leave = !agree;
            }
            if (leave || (agree && !preview->conflict.empty()))
                dispose(std::move(preview));
            else if (agree)
                launch({Install, "", "", retry.index});
            return false;
        }
        if (leave) {
            if (reading)
                reading = false;
            else if (detail.id) {
                detail = {};
                message.clear();
                failed = false;
                build(saved);
            } else
                launch({Local, "", ""});
            return false;
        }
        if (!detail.id) {
            browseInput(m, a, dt);
            return false;
        }
        scroll.tick(dt);
        for (auto& p : a)
            scroll.input(p);
        if (reading) {
            if (m.horizontal() < 0 || m.pressed(PadButton::Cross)) reading = false;
            if (m.vertical()) scroll.jump(scroll.offset() + m.vertical() * 36);
            if (a.empty()) return false;
        }
        int was = list.selected;
        int click = list.update(m, a, dt, int(rows.size()));
        if (was != list.selected) {
            scroll.jump(0);
            reading = false;
        }
        auto row = rows[list.selected];
        if (click >= 0)
            activate(row);
        else if (row.action == Configure && m.pressed(PadButton::R2))
            activate({Toggle, row.label, {}});

        else if (m.horizontal() > 0)
            reading = true;
        return false;
    }
    bool onPage(const std::string& url) const {
        return std::any_of(rows.begin() + firstCard, rows.end(), [&](auto& row) {
            const auto& pics = results[row.index].images;
            return !pics.empty() && pics.front() == url;
        });
    }
    int categoryIndex() const {
        for (int i = 0; i < int(categories.size()); ++i)
            if (categories[i].id == category) return i;
        return 0;
    }
    int cardCount() const { return int(rows.size()) - firstCard; }
    bool more() const { return (page + 1) * per_page < int(results.size()); }
    int hit(float x, float y) const {
        for (int i = 0; i < firstCard; ++i)
            if (controls[i].contains(x, y)) return i;
        int row = cards.at(x, y);
        if (row < 0 || columnWidth <= 0) return -1;
        int col = int((x - cards.view().x) / columnWidth);
        int i = row * columns + col;
        if (col >= columns || i >= cardCount() || !cardBox(i).contains(x, y)) return -1;
        return firstCard + i;
    }
    bool catalogHit(float x, float y) const {
        return hit(x, y) >= 0 || sections.at(x, y) >= 0 || previous.contains(x, y) || next.contains(x, y);
    }
    UiRect cardBox(int i) const {
        auto box = cards.row(i / columns);
        return inset({box.x + columnWidth * (i % columns), box.y, columnWidth, box.h}, 5, 5);
    }
    UiRect settingsBox(int i) const {
        auto box = cardBox(i);
        return {box.right() - 100, box.bottom() - (cardCount() == 1 ? 59.f : 54.f), 92, 48};
    }
    void focus(int i) {
        sidebar = false;
        list.selected = i;
        hover = -1;
        follow = true;
    }
    void changePage(int delta) {
        if ((delta < 0 && page == 0) || (delta > 0 && !more())) return;
        page += delta;
        failed = false;
        message.clear();
        sidebar = false;
        build(firstCard);
    }
    void chooseCategory(int index) {
        category = categories[index].id;
        failed = false;
        message.clear();
        page = 0;
        cards.jump(0);
        build(firstCard);
        sidebar = true;
    }
    void browseInput(const MenuInput& m, const std::vector<MenuAction>& actions, double dt) {
        using Kind = MenuAction::Kind;
        cards.tick(dt);
        int dx = m.horizontal(), dy = m.vertical();
        if (m.pressed(PadButton::Square)) {
            focus(0);
            return activate(rows[0]);
        }
        if (m.pressed(PadButton::L1)) return changePage(-1);
        if (m.pressed(PadButton::R1)) return changePage(1);
        // The rail owns vertical navigation while focused. Right enters its results.
        bool top = sidebar && dy < 0 && sections.selected == 0;
        int pick = sections.update(sidebar ? m : MenuInput{}, actions, dt, int(categories.size()), 0);
        if (pick >= 0) return chooseCategory(pick);
        for (const auto& a : actions) {
            if (cards.input(a)) continue;
            if (a.kind == Kind::Hover || a.kind == Kind::Press) hover = hit(a.x, a.y);
            if (a.kind != Kind::Click) continue;
            if (previous.contains(a.x, a.y)) return changePage(-1);
            if (next.contains(a.x, a.y)) return changePage(1);
            if (clearSearch.contains(a.x, a.y)) {
                query.clear();
                cards.jump(0);
                page = 0;
                failed = false;
                message.clear();
                focus(0);
                return build(0);
            }
            int i = hit(a.x, a.y);
            if (i >= 0) {
                focus(i);
                if (i >= firstCard && settingsBox(i - firstCard).contains(a.x, a.y))
                    if (auto* mod = shortcut(results[rows[i].index].id)) return activate({Configure, mod->id, {}, rows[i].index});
                return activate(rows[i]);
            }
        }
        if (sidebar) {
            if (top)
                focus(0);
            else if (dx > 0) {
                if (categories[sections.selected].id != category) chooseCategory(sections.selected);
                focus(cardCount() ? firstCard : 0);
            }
            return;
        }
        int i = list.selected;
        if (m.pressed(PadButton::Cross)) return activate(rows[i]);
        if (i >= firstCard && (m.pressed(PadButton::L2) || m.pressed(PadButton::R2)))
            if (auto* mod = shortcut(results[rows[i].index].id))
                return activate({m.pressed(PadButton::L2) ? Configure : Toggle, mod->id, {}, rows[i].index});
        if (!dx && !dy) return;
        if (i < firstCard) {
            if ((dx < 0 && i == 0) || (dy > 0 && !cardCount())) {
                sidebar = true;
                sections.focus(categoryIndex());
                hover = -1;
            } else if (dy > 0)
                focus(firstCard);
            else if (dx)
                focus(std::clamp(i + dx, 0, firstCard - 1));
            return;
        }
        int pos = i - firstCard, col = pos % columns;
        if (dx < 0 && !col) {
            sidebar = true;
            sections.focus(categoryIndex());
            hover = -1;
        } else if (dx && col + dx < columns && i + dx < int(rows.size()))
            focus(i + dx);
        else if (dy < 0)
            focus(pos < columns ? 0 : i - columns);
        else if (dy > 0 && (pos / columns + 1) * columns < cardCount())
            focus(std::min(i + columns, int(rows.size()) - 1));
    }
    Texture upload(Ui& ui, const std::shared_ptr<Picture>& picture) {
        Texture out(nullptr, SDL_DestroyTexture);
        if (!picture) return out;
        out.reset(SDL_CreateTexture(ui.renderer(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, picture->w, picture->h));
        if (out && !SDL_UpdateTexture(out.get(), nullptr, picture->rgba.data(), picture->w * 4)) out.reset();
        return out;
    }
    void thumbnail(Ui& ui, UiRect r, const Mod& mod) {
        auto& p = ui.palette();
        ui.fill(r.x, r.y, r.w, r.h, p.deep);
        bool loading = false;
        if (!mod.images.empty()) {
            auto& url = mod.images.front();
            auto it = thumbnails.find(url);
            if (it == thumbnails.end()) {
                loading = true;
                if (!task) launch({PictureFetch, "", ""}, url);
            } else if (auto* tex = it->second.get()) {
                float scale = std::max(r.w / tex->w, r.h / tex->h);
                float w = r.w / scale, h = r.h / scale;
                SDL_FRect src{(tex->w - w) / 2, (tex->h - h) / 2, w, h}, dest{r.x, r.y, r.w, r.h};
                SDL_RenderTexture(ui.renderer(), tex, &src, &dest);
                return;
            }
        }
        ui.label(r, loading ? "Loading preview..." : "No preview", 16, p.muted, .5f);
    }
    void card(Ui& ui, int i) {
        auto& p = ui.palette();
        auto box = cardBox(i);
        const auto& row = rows[firstCard + i];
        const auto& mod = results[row.index];
        bool active = !sidebar && list.selected == i + firstCard;
        bool over = hover == i + firstCard;
        if (active || over)
            ui.selection(box, over);
        else
            ui.fill(box.x, box.y, box.w, box.h, p.panel);
        float caption = cardCount() == 1 ? 69 : 59;
        UiRect picture{box.x + 2, box.y + 2, box.w - 4, box.h - caption - 2};
        thumbnail(ui, picture, mod);
        auto tag = [&](const std::string& label, float y, Color color) {
            if (label.empty()) return;
            float w = std::min(picture.w - 14, Ui::measure(label, 14) + 16);
            UiRect bg{picture.x + 7, y, w, 23};
            ui.fill(bg.x, bg.y, bg.w, bg.h, {7, 12, 24, 218});
            ui.label(inset(bg, 6), label, 14, color, .5f);
        };
        tag(mod.category, picture.y + 7, p.ink);
        tag(row.value, picture.bottom() - 30, p.edge);
        auto x = box.x + 12, y = picture.bottom();
        float width = box.w - 24;
        if (shortcut(mod.id)) {
            auto button = settingsBox(i);
            menu_button(ui, button, "Settings");
            width = button.x - x - 4;
        }
        ui.label({x, y + 3, width, caption * .5f}, mod.name, cardCount() == 1 ? 24 : 19, p.ink, 0, FontFace::Title);
        ui.label({x, y + caption * .5f, width, caption * .45f}, byline(mod), 15, active ? p.ink : p.muted);
        if (active)
            ui.frame(box.x, box.y, box.w, box.h, p.edge);
        else if (over)
            ui.frame(box.x, box.y, box.w, box.h, p.bright);
    }
    void drawCatalog(Ui& ui, UiRect area) {
        auto& p = ui.palette();
        if (!pendingUrl.empty()) {
            if (onPage(pendingUrl)) thumbnails.insert_or_assign(pendingUrl, upload(ui, pendingThumb));
            pendingUrl.clear();
            pendingThumb.reset();
        }
        const float bar = ui.touch() ? 56 : 49;
        const float unit = std::min(1.f, area.w / 800);
        float right = area.right() - 6;
        const float widths[] = {0, 178, 152, 90};
        auto on = [&](int i) { return (!sidebar && list.selected == i) || hover == i; };
        for (int i = firstCard - 1; i >= 1; --i) {
            float w = widths[i] * unit;
            controls[i] = {right - w, area.y, w, bar};
            right -= w;
            auto label = rows[i].label;
            if (i == 1 && unit > .95f) label = "Sort   " + label;
            menu_button(ui, controls[i], label, on(i));
        }
        controls[0] = {area.x + 6, area.y, right - area.x - 8, bar};
        auto field = inset(controls[0], 2, 6);
        ui.fill(field.x, field.y, field.w, field.h, p.deep);
        ui.frame(field.x, field.y, field.w, field.h, on(0) ? p.edge : p.muted);
        float cx = field.x + 17, cy = field.y + field.h / 2 - 2;
        auto color = on(0) ? p.edge : p.ink;
        ui.fill_circle(cx, cy, 7, color);
        ui.fill_circle(cx, cy, 5, p.deep);
        for (int k = 4; k <= 10; ++k)
            ui.fill(cx + k, cy + k, 2, 2, color);
        clearSearch = {};
        if (!query.empty()) {
            clearSearch = {field.right() - 54, area.y, 54, bar};
            ui.label(clearSearch, "Clear", 15, p.bright, .5f);
        }
        ui.label({field.x + 37, field.y, field.w - 43 - clearSearch.w, field.h},
                 query.empty() ? "Search by title or author" : query, 18, query.empty() ? p.muted : p.ink);
        area.y += bar;
        area.h -= bar;
        const float rail = std::clamp(area.w * .225f, 155.f, 295.f);
        ui.fill(area.x, area.y, rail, area.h, p.deep);
        ui.label({area.x + 13, area.y, rail - 21, 33}, "Categories", 18, p.ink, 0, FontFace::Title);
        sections.draw(
            ui, {area.x, area.y + 33, rail, area.h - 33}, int(categories.size()),
            [&](int i, UiRect r, bool selected, bool pressed) {
                auto& c = categories[i];
                bool focus = selected && sidebar;
                if (focus || pressed)
                    ui.selection(r, pressed);
                else if (category == c.id)
                    ui.fill(r.x, r.y, r.w, r.h, p.panel);
                if (category == c.id) ui.fill(r.x, r.y, 4, r.h, p.edge);
                float indent = 14 + std::min(c.depth, 4) * 12;
                ui.label({r.x + indent, r.y, r.w - indent - 40, r.h}, c.name, 17, p.ink);
                ui.label({r.right() - 40, r.y, 29, r.h}, std::to_string(c.count), 15, focus ? p.ink : p.muted, 1);
            },
            false, ui.touch() ? 48 : 38);
        area.x += rail + 3;
        area.w -= rail + 6;
        previous = next = {};
        if (results.size() > per_page) {
            float height = ui.touch() ? 46 : 39;
            area.h -= height;
            if (page) {
                previous = {area.x, area.bottom(), 105, height};
                menu_button(ui, previous, "Previous");
            }
            if (more()) {
                next = {area.right() - 105, area.bottom(), 105, height};
                menu_button(ui, next, "Next");
            }
            ui.label({area.x, area.bottom(), area.w, height},
                     std::to_string(page + 1) + " / " + std::to_string((results.size() + per_page - 1) / per_page), 16, p.ink,
                     .5f);
        }
        const int cols = std::clamp(int(area.w / 245), 1, std::clamp(cardCount(), 1, 4));
        if (columns != cols || area.h != cards.view().h || area.w != cards.view().w) follow = true;
        columns = cols;
        columnWidth = area.w / columns;
        float pitch = columnWidth * .5625f + 61;
        if (cardCount() == 1) pitch = std::clamp(pitch + 10, 185.f, std::max(185.f, area.h));
        cards.layout(area, ((cardCount() + columns - 1) / columns) * pitch, pitch);
        if (follow && list.selected >= firstCard) cards.show_row((list.selected - firstCard) / columns);
        follow = false;
        {
            MenuClip clip(ui, area);
            if (!cardCount()) {
                ui.label({area.x, area.y + area.h * .4f, area.w, 32}, query.empty() ? "No mods yet" : "No matches", 22, p.ink,
                         .5f, FontFace::Title);
                ui.label({area.x, area.y + area.h * .4f + 34, area.w, 28},
                         query.empty() ? "Choose another category or refresh later."
                                       : "Try a different title, author or category.",
                         16, p.muted, .5f);
            }
            for (int i = cards.first() * columns; i < std::min(cardCount(), cards.end() * columns); ++i)
                card(ui, i);
            cards.draw(ui);
        }
        std::string hint = "{Cross} Select   {Square} Search   ";
        if (!sidebar && list.selected >= firstCard)
            if (auto* mod = shortcut(results[rows[list.selected].index].id))
                hint += mod->enabled ? "{L2} Settings   {R2} Disable   " : "{L2} Settings   {R2} Enable   ";
        hint += results.size() > per_page ? "{L1} {R1} Page   " : "{Left} Categories   ";
        ui.footer(hint + "{Triangle} Back");
    }
    void panel(Ui& ui, UiRect r) {
        const auto* m = &detail;
        auto& p = ui.palette();
        ui.fill(r.x, r.y, r.w, r.h, p.panel);
        auto url = m->images.empty() ? std::string() : m->images[slide];
        if (!url.empty() && url != texture_url && !task && !preview) launch({PictureFetch, "", ""}, url);
        if (url == texture_url && image && !texture) texture = upload(ui, image);
        auto box = inset(r, 14, 8);
        float height = std::min(box.w * .5625f, box.h * .46f);
        std::vector<std::string> lines;
        auto append = [&](const std::string& s) {
            if (s.empty()) return;
            auto wrap = Ui::wrap(s, box.w * Ui::kBodyEm / 16);
            lines.insert(lines.end(), wrap.begin(), wrap.end());
            lines.push_back("");
        };
        if (auto it = installed.find(m->id); it != installed.end())
            append(it->second.conflict.empty() ? status(m->id) : it->second.conflict);
        if (rows[list.selected].action == Download) append(detail.files[rows[list.selected].index].description);
        append(m->text);
        if (!m->credits.empty()) append("Credits   " + m->credits);
        if (!m->notes.empty()) append("Latest update   " + m->notes);
        scroll.layout(r, height + 82 + 21 * float(lines.size()), 21);
        MenuClip clip(ui, r);
        float y = box.y - scroll.offset();
        if (url == texture_url && texture) {
            float scale = std::min(box.w / image->w, height / image->h);
            SDL_FRect dst{box.x + (box.w - scale * image->w) / 2, y, scale * image->w, scale * image->h};
            SDL_RenderTexture(ui.renderer(), texture.get(), nullptr, &dst);
        } else
            ui.label({box.x, y, box.w, height}, url.empty() || url == texture_url ? "No preview" : "Loading preview...", 16,
                     p.muted, .5f);
        y += height + 4;
        ui.label({box.x, y, box.w, 30}, m->name, 21, p.ink, 0, FontFace::Title);
        ui.label({box.x, y + 30, box.w, 22}, byline(*m), 16, p.muted);
        y += 59;
        for (auto& line : lines) {
            if (y > box.bottom()) break;
            if (y + 21 >= r.y) ui.label({box.x, y, box.w, 21}, line, 16, p.ink);
            y += 21;
        }
        scroll.draw(ui);
        if (reading) ui.fill(r.x, r.y, 3, r.h, p.edge);
    }
    void draw(Ui& ui) {
        auto& p = ui.palette();
        std::string hint = detail.id ? "Files and screenshots"
                                     : std::to_string(results.size()) + (results.size() == 1 ? " mod" : " mods") +
                                           "   /   Page " + std::to_string(page + 1);
        if (busy() && task->action == Local)
            menu_header(ui, "GameBanana", {});
        else
            menu_header(ui, editor ? "Mod settings" : "GameBanana",
                        busy()   ? ""
                        : editor ? "GameBanana"
                                 : hint,
                        &back, busy() || editor ? "Cancel" : "Back");
        if (keyboard.is_open()) return keyboard.draw(ui, editing);
        auto r = menu_body(ui);
        if (busy()) {
            auto total = task->progress.total.load();
            float fraction = total ? std::min(1.f, float(task->progress.done.load()) / float(total)) : 0;
            std::string title = task->action == Install    ? "Installing"
                                : task->action == Download ? "Downloading and checking ZIP"
                                : task->action == Check    ? "Checking for updates"
                                                           : "Loading GameBanana";
            if (task->action == Toggle || task->action == Configure) title = "Checking installed mod...";
            if (task->action == Save) title = "Saving settings...";
            if (task->cancel) title = "Cancelling...";
            if (task->action == Local) title = "Reading installed mods...";
            if (total && !task->cancel) title += "   " + std::to_string(int(fraction * 100)) + "%";
            ui.label({r.x, r.y + r.h * .38f, r.w, 38}, title, 21, p.ink, .5f, FontFace::Title);
            if (total) ui.bar(r.x + r.w * .2f, r.y + r.h * .38f + 46, r.w * .6f, 7, fraction, p.edge);
            if (task->action != Local) ui.footer("{Triangle} Cancel");
            return;
        }
        if (!message.empty()) r = menu_message(ui, r, message, failed);
        if (editor) return drawEditor(ui, r);
        if (!detail.id) return drawCatalog(ui, r);
        auto left = UiRect{r.x, r.y, r.w * .49f, r.h};
        list.draw(
            ui, left, int(rows.size()),
            [&](int i, UiRect box, bool on, bool pressed) {
                auto& row = rows[i];
                if (row.action == Configure) {
                    auto* mod = local(row.label);
                    // Bundled variants can share a display name. Use their distinct folder IDs.
                    const auto label = shortcut(detail.id) ? "Mod settings" : "Settings   /   " + row.label;
                    return menu_row(ui, box, label, row.value, on && !reading, false, mod && mod->for_disc, pressed);
                }
                if (row.action != Download) return menu_row(ui, box, row.label, row.value, on && !reading, false, true, pressed);
                if ((on && !reading) || pressed)
                    ui.selection(box, pressed);
                else
                    ui.fill(box.x, box.bottom() - 1, box.w, 1, p.line);

                ui.label({box.x + 13, box.y + 1, box.w - 25, box.h * .52f}, row.label, 17, p.ink);
                ui.label({box.x + 13, box.y + box.h * .52f, box.w - 25, box.h * .45f}, row.value, 14, p.muted);
            },
            false, ui.touch() ? 53 : 44);
        panel(ui, {left.right(), r.y, r.w - left.w, r.h});
        const auto& focused = rows[list.selected];
        auto* target = focused.action == Configure ? local(focused.label) : nullptr;
        if (!reading && target && target->for_disc)
            ui.footer("{Cross} Settings   {R2} Toggle   {Right} Details   {Triangle} Back");
        else
            ui.footer(reading ? "{Up/Down} Scroll   {Left} List   {Triangle} Back"
                              : "{Cross} Select   {Right} Details   {L1} {R1} Jump   {Triangle} Back");
        if (preview) {
            std::vector<std::string> lines{preview->file.name};
            if (!preview->conflict.empty()) lines.push_back(preview->conflict);
            for (auto& name : preview->destinations)
                lines.push_back((preview->before.paths.count(name) ? "Replace mods/" : "Install mods/") + name);
            bool blocked = !preview->conflict.empty();
            menu_dialog(ui, blocked ? "Cannot install" : "Install from GameBanana?", lines, "Cancel",
                        blocked ? "Back" : "Install", affirmative, cancel, accept, &question);
        }
    }
};

ModBrowser::ModBrowser(gb::Transport transport) : transport_(std::move(transport)) {}
bool ModBrowser::busy() const {
    return state_ && state_->busy();
}
ModBrowser::~ModBrowser() = default;
void ModBrowser::open(int game, std::string data, SDL_Window* window, const Vfs* vfs, const IniDocument& config, Host host) {
    state_ = std::make_unique<State>();
    state_->host = std::move(host);
    state_->vfs = vfs;
    state_->session = std::make_shared<Session>(game, std::move(data), transport_);
    state_->session->config = config;
    if (vfs) {
        state_->session->key = vfs->disc_key();
        if (vfs->base()) state_->session->serial = vfs->base()->serial();
    }
    state_->window = window;
    state_->launch({Listing, "", ""});
}
void ModBrowser::event(const SDL_Event& e) {
    if (state_->keyboard.is_open() && state_->typed == TextKeyboard::Result::None)
        state_->typed = text_field_event(e, state_->editing, false);
}
bool ModBrowser::clickable(float x, float y) const {
    auto& s = *state_;
    if (s.keyboard.is_open()) return s.keyboard.clickable(x, y);
    if (s.editor && !s.busy()) return s.back.contains(x, y) || s.editor->list.at(x, y) >= 0 || s.editor->save.contains(x, y);
    if (s.preview) return s.cancel.contains(x, y) || s.accept.contains(x, y);
    return s.back.contains(x, y) || (!s.busy() && (s.detail.id ? s.list.at(x, y) >= 0 : s.catalogHit(x, y)));
}
void ModBrowser::cancel_contact() {
    if (state_) {
        if (state_->editor) state_->editor->list.cancel();
        state_->list.cancel();
        state_->sections.cancel();
        state_->cards.stop();
        state_->hover = -1;
        state_->scroll.stop();
        state_->question.stop();
    }
}
bool ModBrowser::update(const MenuInput& menu, const std::vector<MenuAction>& actions, double dt) {
    if (!state_->update(menu, actions, dt)) return false;
    scanned = std::move(state_->task->scanned);
    state_.reset();
    return true;
}
void ModBrowser::draw(Ui& ui) {
    state_->draw(ui);
}
} // namespace gt3r
