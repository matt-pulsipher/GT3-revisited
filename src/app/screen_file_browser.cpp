// The game's own file browser (platform/file_window.h): the folders and files on this computer, on a page of the game, for a
// file to open, a folder, or a place to save a file. A VR headset shows only the game's pages, so there it takes the place of
// the system's file window; elsewhere it opens when the system's file window cannot.

#include "app/app.h"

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

    bool clickable(float x, float y) const override { return row_at(x, y) >= 0; }

    void on_event(App& app, const SDL_Event& e) override {
        if (float x, y; xr_hover(e, x, y)) // the VR pointer focuses what it is over (ui.h)
            if (int i = row_at(x, y); i >= 0) sel_ = i;
        if (e.type == SDL_EVENT_MOUSE_WHEEL && !rows_.empty()) sel_ = std::clamp(sel_ - int(e.wheel.y), 0, int(rows_.size()) - 1);
        switch (gesture_.feed(e)) {
        case Gesture::Result::Down: pressed_ = row_at(gesture_.x(), gesture_.y()); break;
        case Gesture::Result::Tap: {
            const int i = std::exchange(pressed_, -1);
            if (i >= 0 && i == row_at(gesture_.x(), gesture_.y())) sel_ = i, activate(app);
            break;
        }
        case Gesture::Result::DragStart:
        case Gesture::Result::Up: pressed_ = -1; break;
        default: break;
        }
    }

    void update(App& app, double) override {
        const MenuInput& m = app.menu();
        const int n = int(rows_.size());
        if (n > 0) {
            const int step = m.vertical() + 10 * m.horizontal();
            int to = std::clamp(sel_ + step, 0, n - 1);
            while (step && to > 0 && to < n - 1 && rows_[size_t(to)].kind == Row::Heading) to += step > 0 ? 1 : -1;
            if (rows_[size_t(to)].kind != Row::Heading) sel_ = to;
        }
        if (m.pressed(PadButton::Cross) || m.pressed(PadButton::Start)) activate(app);
        else if (m.pressed(PadButton::Circle) || m.pressed(PadButton::Triangle)) close(app, "");
    }

    void render(App&, Ui& ui) override {
        ui.header(title(), "");
        const UiRect& S = ui.safe();
        ui.text_center(30, Ui::elide(dir_, S.w - 40), colors::kDim);
        const float x = S.x + std::floor(S.w * 0.15f), w = std::floor(S.w * 0.7f), top = 46, rh = 19;
        const int shown = std::max(1, int((S.bottom() - 24 - top) / rh));
        const int first = ui.list_window(int(rows_.size()), sel_, shown);
        rects_.assign(rows_.size(), UiRect{});
        for (int i = first; i < int(rows_.size()) && i < first + shown; ++i) {
            const Row& r = rows_[size_t(i)];
            const float y = top + rh * float(i - first);
            if (r.kind == Row::Heading) {
                ui.text(x, y + 6, r.label, colors::kAccent);
                continue;
            }
            const UiRect box{x, y, w, rh - 3};
            rects_[size_t(i)] = box;
            const bool focused = i == sel_, pressed = i == pressed_ && gesture_.active();
            ui.fill_round(box.x, box.y, box.w, box.h, 4, pressed ? Color{62, 70, 100} : focused ? colors::kHighlight : colors::kPanel);
            if (focused) ui.frame_round(box.x, box.y, box.w, box.h, 4, 1, colors::kAccent);
            const float ty = std::floor(box.y + (box.h - Ui::kChar) / 2);
            const float vw = r.value.empty() ? 0 : Ui::text_width(r.value) + 16;
            ui.text(box.x + 8, ty, Ui::elide(r.label, box.w - 16 - vw), focused ? colors::kAccent : colors::kText);
            if (!r.value.empty()) ui.text_right(box.right() - 8, ty, r.value, colors::kDim);
        }
        ui.scrollbar({x + w + 4, top, 3, rh * float(shown)}, rh * float(rows_.size()), rh * float(first));
        ui.footer("{Up/Down}: select    {Cross}: choose    {Circle}: back");
    }

    TouchLayout touch_layout() const override { return TouchLayout::None; } // rows are tapped directly

private:
    struct Row {
        enum Kind { Heading, Choose, File, Folder } kind;
        std::string label, value, path;
    };

    std::string title() const {
        if (!request_.title.empty()) {
            std::string t = request_.title;
            for (char& c : t) c = char(std::toupper(static_cast<unsigned char>(c)));
            return t;
        }
        switch (request_.kind) {
        case Request::Kind::OpenFolder: return "CHOOSE A FOLDER";
        case Request::Kind::SaveFile: return "SAVE A FILE";
        default: return "CHOOSE A FILE";
        }
    }

    int row_at(float x, float y) const {
        for (size_t i = 0; i < rects_.size(); ++i)
            if (rects_[i].w > 0 && rects_[i].contains(x, y)) return int(i);
        return -1;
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
        rects_.clear();
        sel_ = 0;
        while (sel_ < int(rows_.size()) && rows_[size_t(sel_)].kind == Row::Heading) ++sel_;
    }

    Request request_;
    platform::FileWindowAnswer answer_;
    std::string dir_;
    std::vector<Row> rows_;
    std::vector<UiRect> rects_; // last frame's, for taps and the pointer
    int sel_ = 0, pressed_ = -1;
    Gesture gesture_;
};

} // namespace

std::unique_ptr<Screen> make_file_browser_screen(platform::FileWindowRequest request, platform::FileWindowAnswer answer) {
    return std::make_unique<FileBrowserScreen>(std::move(request), std::move(answer));
}

} // namespace gt3r
