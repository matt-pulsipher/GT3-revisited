// The game's own file browser (platform/file_window.h): the folders and files on this computer, on a page of the game, for a
// file to open, a folder, or a place to save a file. A VR headset shows only the game's pages, so there it takes the place of
// the system's file window; elsewhere it opens when the system's file window cannot.

#include "app/app.h"
#include "app/menu_table.h"

#include "base/file.h"
#include "platform/file_window.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

namespace gt3r {

namespace {

using Request = platform::FileWindowRequest;

class FileBrowserScreen : public Screen {
public:
    FileBrowserScreen(Request request, platform::FileWindowAnswer answer)
        : request_(std::move(request)), answer_(std::move(answer)) {
        go(platform::browse_start_folder(request_.browse_start.empty() ? request_.start : request_.browse_start));
    }
    ~FileBrowserScreen() override { finish(""); } // (closed with the pages under it: cancelled)

    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool clickable(float x, float y) const override { return back_.contains(x, y) || table_.clickable(x, y); }
    void cancel_contact() override { pointer_.clear(); table_.cancel(); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }

    void update(App& app, double dt) override {
        const MenuInput& m = app.menu();
        const int n = int(rows_.size());
        const auto actions = pointer_.take();
        if (m.pressed(PadButton::Circle) || m.pressed(PadButton::Triangle)) return close(app, "");
        table_.tick(dt);
        for (const auto& a : actions) {
            if (a.kind == MenuAction::Kind::Back || (a.kind == MenuAction::Kind::Click && back_.contains(a.x, a.y)))
                return close(app, "");
            const auto hit = table_.input(a);
            if (hit.row < 0 || hit.row >= n) continue;
            sel_ = hit.row;
            if (hit.kind == MenuFields::Kind::Activate) return activate(app);
        }
        if (n > 0) {
            const int step = m.vertical() + 10 * m.horizontal();
            int to = std::clamp(sel_ + step, 0, n - 1);
            while (step && to > 0 && to < n - 1 && rows_[size_t(to)].kind == Row::Heading) to += step > 0 ? 1 : -1;
            if (rows_[size_t(to)].kind != Row::Heading) sel_ = to;
            if (step) reveal_ = true;
        }
        if (m.pressed(PadButton::Cross) || m.pressed(PadButton::Start)) activate(app);
    }

    void render(App&, Ui& ui) override {
        menu_header(ui, title(), dir_, &back_, "Cancel");
        table_.draw(ui, menu_body(ui), int(rows_.size()), sel_, std::exchange(reveal_, false),
                    [&](int i) { return rows_[size_t(i)].kind == Row::Heading ? 27.0f : ui.row_height(); },
                    [&](int i, UiRect box, bool on, bool down) {
                        const Row& row = rows_[size_t(i)];
                        const bool title = row.kind == Row::Heading;
                        const MenuField field{title ? MenuField::Style::Heading : MenuField::Style::Action, row.label, row.value};
                        const auto place = field.draw(ui, box, on, down, i);
                        if (!title) table_.add(place);
                    });
        ui.footer("{Up/Down} Select   {Left/Right} Page   {Cross} Choose   {Triangle} Cancel");
    }

private:
    struct Row {
        enum Kind { Heading, Choose, File, Folder } kind;
        std::string label, value, path;
    };

    std::string title() const {
        if (!request_.title.empty()) return request_.title;
        switch (request_.kind) {
        case Request::Kind::OpenFolder: return "Choose a folder";
        case Request::Kind::SaveFile: return "Save a file";
        default: return "Choose a file";
        }
    }

    void finish(const std::string& path) {
        if (!answer_) return;
        auto answer = std::move(answer_);
        answer_ = nullptr;
        answer(path, "");
    }

    void close(App& app, const std::string& path) {
        app.pop();
        finish(path);
    }

    void activate(App& app) {
        if (sel_ < 0 || sel_ >= int(rows_.size())) return;
        const Row r = rows_[size_t(sel_)];
        if (r.kind == Row::Choose || r.kind == Row::File) close(app, r.path);
        else if (r.kind == Row::Folder) go(r.path);
    }

    void go(std::string dir) {
        dir_ = std::move(dir);
        std::vector<HostDirEntry> folders, files;
        for (const HostDirEntry& e : host_dir_entries(dir_)) {
            if (e.name.empty() || e.name[0] == '.') continue;
            if (e.dir) folders.push_back(e);
            else if (request_.kind != Request::Kind::OpenFolder && platform::browse_matches(e.name, request_.extensions)) files.push_back(e);
        }
        rows_.clear();
        if (request_.kind == Request::Kind::OpenFolder) rows_.push_back({Row::Choose, "Choose this folder", "", dir_});
        if (request_.kind == Request::Kind::SaveFile) {
            const std::string path = platform::browse_child(dir_, request_.name, false);
            rows_.push_back({Row::Choose, (host_path_exists(path) ? "Replace " : "Save here as ") + request_.name, "", path});
        }
        if (!files.empty()) {
            rows_.push_back({Row::Heading, request_.kind == Request::Kind::SaveFile ? "Replace a file" : "Files here", "", ""});
            for (const HostDirEntry& e : files)
                rows_.push_back({Row::File, e.name, platform::browse_size_text(e.size), platform::browse_child(dir_, e.name, false)});
        }
        rows_.push_back({Row::Heading, "Folders", "", ""});
        if (std::string up = platform::browse_parent(dir_); !up.empty()) rows_.push_back({Row::Folder, "Up one folder", "..", up});
        for (const HostDirEntry& e : folders) rows_.push_back({Row::Folder, e.name, "", platform::browse_child(dir_, e.name, true)});
        rows_.push_back({Row::Heading, "Places", "", ""});
        for (const platform::BrowsePlace& p : platform::browse_places()) rows_.push_back({Row::Folder, p.name, p.dir, p.dir});
        table_.reset();
        reveal_ = true;
        sel_ = 0;
        while (sel_ < int(rows_.size()) && rows_[size_t(sel_)].kind == Row::Heading) ++sel_;
    }

    Request request_;
    platform::FileWindowAnswer answer_;
    std::string dir_;
    std::vector<Row> rows_;
    MenuTable table_;
    UiRect back_{};
    PointerInput pointer_;
    bool reveal_ = true;
    int sel_ = 0;
};

} // namespace

std::unique_ptr<Screen> make_file_browser_screen(platform::FileWindowRequest request, platform::FileWindowAnswer answer) {
    return std::make_unique<FileBrowserScreen>(std::move(request), std::move(answer));
}

} // namespace gt3r
