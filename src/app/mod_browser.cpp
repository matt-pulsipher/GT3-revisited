#include "app/mod_browser.h"
#include "app/text_keyboard.h"
#include "base/config.h"
#include "vfs/gamebanana_install.h"
#include <SDL3/SDL_misc.h>
#include <SDL3/SDL_render.h>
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
    Category,
    Previous,
    Next,
    Link,
    Slide,
    Local
};
struct Row {
    Action action;
    std::string label, value;
    int index = 0;
};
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
    std::vector<Mod> catalog;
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
    MenuList list;
    MenuScroll scroll, question;
    TextKeyboard keyboard;
    TextKeyboard::Result typed = TextKeyboard::Result::None;
    UiRect back, cancel, accept;
    std::string query, editing, category, message, texture_url;
    std::vector<Mod> catalog, results;
    Inventory installed;
    std::set<int> updates;
    Mod detail;
    std::vector<Row> rows;
    int page = 0, slide = 0, saved = 0, order = 0;
    bool reading = false, affirmative = false, failed = false;
    std::shared_ptr<Task> task;
    std::shared_ptr<Preview> preview;
    std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)> texture{nullptr, SDL_DestroyTexture};
    std::shared_ptr<Picture> image;
    Row retry{};
    ~State() {
        if (task) task->cancel = true;
        if (keyboard.is_open()) stop_text_input(window);
        dispose(std::move(preview));
    }
    bool busy() const { return task && task->action != PictureFetch; }
    std::string status(int id) const {
        auto i = installed.find(id);
        if (i == installed.end()) return {};
        if (!i->second.conflict.empty()) return i->second.file ? "Conflict" : "Possible external install";
        if (updates.count(id)) return "Update available";
        return i->second.version.empty() ? "Installed" : "Installed v" + i->second.version;
    }
    void build(int focus = 0) {
        rows.clear();
        reading = false;
        scroll = {};
        if (detail.id) {
            rows.push_back({Link, "Open on GameBanana", "Submission"});
            if (detail.images.size() > 1)
                rows.push_back(
                    {Slide, "Next screenshot", std::to_string(slide + 1) + " / " + std::to_string(detail.images.size())});
            for (size_t i = 0; i < detail.files.size(); ++i) {
                auto& f = detail.files[i];
                auto label = f.name + "   " + size_label(f.size);
                if (!f.version.empty()) label += "   v" + f.version;
                std::string action = f.blocked.empty() ? "Download & review" : f.blocked;
                if (auto it = installed.find(detail.id); it != installed.end() && it->second.file == f.id) action = "Installed";
                rows.push_back({Download, label, action, int(i)});
            }
            if (detail.files.empty()) message = "No files available. See the submission.";
        } else {
            results = filter(catalog, Sort(order), query, category);
            page = std::clamp(page, 0, std::max(0, (int(results.size()) - 1) / per_page));
            rows.push_back({Order, "Sort", sorts[order]});
            rows.push_back({Search, "Search", query.empty() ? "Title or author" : query});
            rows.push_back({Category, "Category", category.empty() ? "All" : category});
            rows.push_back({Check, "Check for updates", "Installed mods"});
            for (int i = page * per_page; i < std::min((page + 1) * per_page, int(results.size())); ++i)
                rows.push_back({Details, results[i].name, status(results[i].id), i});
            if (page) rows.push_back({Previous, "Previous page", std::to_string(page)});
            if (int(results.size()) > (page + 1) * per_page) rows.push_back({Next, "Next page", std::to_string(page + 2)});
            rows.push_back({Listing, "Refresh catalog", "GameBanana"});
        }
        if (failed) rows.insert(rows.begin(), {retry.action, "Retry", "", retry.index});
        list.reset(std::clamp(focus, 0, int(rows.size()) - 1));
    }
    const Mod* selected() const {
        if (detail.id) return &detail;
        if (results.empty()) return nullptr;
        auto& r = rows[list.selected];
        return &results[r.action == Details ? r.index : page * per_page];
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
                case Download:
                    t->preview = prepare(*t, s->client, s->data, t->detail, t->detail.files[index]);
                    break;
                case Install:
                    commit(*t, s->data, *t->preview);
                    t->message = "Installed. Return to Mods to manage it.";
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
    void poll() {
        auto t = std::move(task);
        if (t->action == PictureFetch) {
            texture_url = t->url;
            image = t->image;
            texture.reset();
            return;
        }
        if (t->cancel && t->message.empty()) {
            message = "Cancelled.";
            dispose(std::move(t->preview));
            build(detail.id ? 0 : saved);
            return;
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
            build(catalog.empty() ? 0 : 4);
            break;
        case Check:
            installed = std::move(t->installed);
            updates = std::move(t->updates);
            build(3);
            break;
        case Details:
            detail = std::move(t->detail);
            installed.erase(detail.id);
            installed.merge(t->installed);
            slide = 0;
            build(detail.files.empty() ? 0 : detail.images.size() > 1 ? 2 : 1);
            break;
        case Download:
            preview = std::move(t->preview);
            affirmative = false;
            question = {};
            break;
        case Install: {
            auto& f = t->preview->file;
            installed[detail.id] = {f.id, f.added, f.version.empty() ? detail.version : f.version, {}, {}};
            updates.erase(detail.id);
            dispose(std::move(t->preview));
            build();
            break;
        }
        default:
            break;
        }
    }
    void activate(Row row, int step = 1) {
        if (failed && list.selected == 0) return launch(retry);
        if (failed) {
            failed = false;
            build(list.selected - 1);
        }
        message.clear();
        switch (row.action) {
        case Search:
            editing = query;
            keyboard.open("Search GameBanana", "Search", false);
            start_text_input(window, true);
            return;
        case Order:
            order = (order + step + 3) % 3;
            page = 0;
            return build();
        case Category: {
            std::set<std::string> names{""};
            for (auto& m : catalog)
                names.insert(m.category);
            auto it = names.find(category);
            if (it == names.end()) it = names.begin();
            if (step < 0) {
                if (it == names.begin()) it = names.end();
                --it;
            } else if (++it == names.end())
                it = names.begin();
            category = *it;
            page = 0;
            return build(2);
        }
        case Previous:
            --page;
            return build(4);
        case Next:
            ++page;
            return build(4);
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
                if (result == TextKeyboard::Result::Done) query = editing, page = 0;
                build(1);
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
        else if (int d = m.horizontal()) {
            if (row.action == Category || row.action == Order)
                activate(row, d);
            else if (d > 0)
                reading = true;
        }
        return false;
    }
    void panel(Ui& ui, UiRect r) {
        auto* m = selected();
        auto& p = ui.palette();
        ui.fill(r.x, r.y, r.w, r.h, p.panel);
        if (!m) {
            ui.label(inset(r, 12), "No matching mods", 18, p.muted, .5f);
            return;
        }
        auto url = m->images.empty() ? std::string() : m->images[detail.id ? slide : 0];
        if (!url.empty() && url != texture_url && !task && !preview) launch({PictureFetch, "", ""}, url);
        if (url == texture_url && image && !texture) {
            texture.reset(SDL_CreateTexture(ui.renderer(), SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, image->w, image->h));
            if (texture) SDL_UpdateTexture(texture.get(), nullptr, image->rgba.data(), image->w * 4);
        }
        auto box = inset(r, 14, 8);
        float height = std::min(box.w * .5625f, box.h * (detail.id ? .46f : .60f));
        std::vector<std::string> lines;
        auto append = [&](const std::string& s) {
            if (s.empty()) return;
            auto wrap = Ui::wrap(s, box.w * Ui::kBodyEm / 16);
            lines.insert(lines.end(), wrap.begin(), wrap.end());
            lines.push_back("");
        };
        if (auto it = installed.find(m->id); it != installed.end())
            append(it->second.conflict.empty() ? status(m->id) : it->second.conflict);
        if (detail.id && rows[list.selected].action == Download) append(detail.files[rows[list.selected].index].description);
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
            menu_header(ui, "GameBanana", busy() ? "" : hint, &back, busy() ? "Cancel" : "Back");
        if (keyboard.is_open()) return keyboard.draw(ui, editing);
        auto r = menu_body(ui);
        if (busy()) {
            auto total = task->progress.total.load();
            float fraction = total ? std::min(1.f, float(task->progress.done.load()) / float(total)) : 0;
            std::string title = task->action == Install    ? "Installing"
                                : task->action == Download ? "Downloading and checking ZIP"
                                : task->action == Check    ? "Checking for updates"
                                                           : "Loading GameBanana";
            if (task->cancel) title = "Cancelling...";
            if (task->action == Local) title = "Reading installed mods...";
            if (total && !task->cancel) title += "   " + std::to_string(int(fraction * 100)) + "%";
            ui.label({r.x, r.y + r.h * .38f, r.w, 38}, title, 21, p.ink, .5f, FontFace::Title);
            if (total) ui.bar(r.x + r.w * .2f, r.y + r.h * .38f + 46, r.w * .6f, 7, fraction, p.edge);
            if (task->action != Local) ui.footer("{Triangle} Cancel");
            return;
        }
        if (!message.empty()) r = menu_message(ui, r, message, failed);
        auto left = UiRect{r.x, r.y, r.w * .49f, r.h};
        list.draw(
            ui, left, int(rows.size()),
            [&](int i, UiRect box, bool on, bool pressed) {
                auto& row = rows[i];
                if (row.action != Details && row.action != Download)
                    return menu_row(ui, box, row.label, row.value, on && !reading, false, true, pressed);
                if ((on && !reading) || pressed)
                    ui.selection(box, pressed);
                else
                    ui.fill(box.x, box.bottom() - 1, box.w, 1, p.line);
                auto sub = row.action == Details ? byline(results[row.index]) + "   " + row.value : row.value;
                ui.label({box.x + 13, box.y + 1, box.w - 25, box.h * .52f}, row.label, 17, p.ink);
                ui.label({box.x + 13, box.y + box.h * .52f, box.w - 25, box.h * .45f}, sub, 14, p.muted);
            },
            false, ui.touch() ? 53 : 44);
        panel(ui, {left.right(), r.y, r.w - left.w, r.h});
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
void ModBrowser::open(int game, std::string data, SDL_Window* window, const Vfs* vfs, const IniDocument& config) {
    state_ = std::make_unique<State>();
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
    if (s.preview) return s.cancel.contains(x, y) || s.accept.contains(x, y);
    return s.back.contains(x, y) || (!s.busy() && s.list.at(x, y) >= 0);
}
void ModBrowser::cancel_contact() {
    if (state_) {
        state_->list.cancel();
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
