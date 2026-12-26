#pragma once

#include "app/landscape.h"

namespace gt3r {

// Lists containing both compact read-only data and interactive rows. The
// caller supplies heights and draws only the visible controls. Rebuilds
// retain the offset unless navigation explicitly asks to show a row.
class MenuTable {
public:
    void cancel() { fields_.cancel(); scroll_.stop(); pressed_ = -1; }
    void reset() { cancel(); scroll_.jump(0); fields_.places.clear(); last_pitch_ = 0; }
    bool clickable(float x, float y) const { return fields_.at(x, y, scroll_) != nullptr; }
    void tick(double dt) { scroll_.tick(dt); }
    MenuFields::Hit input(const MenuAction& a) {
        const auto hit = fields_.input(a, scroll_);
        // A field can have a screen-wide action id (e.g. a setting in
        // the second column). Its pressed highlight belongs to this row.
        if (fields_.pressed() < 0) pressed_ = -1;
        else if (a.kind == MenuAction::Kind::Press) pressed_ = row_at(a.y - scroll_.view().y + scroll_.offset());
        return hit;
    }
    int pressed() const { return fields_.pressed(); }
    void add(MenuField::Place p) { fields_.places.push_back(p); }
    void top() { scroll_.jump(0); }
    bool showing(int i) const {
        if (i < 0 || i + 1 >= int(tops_.size())) return false;
        const float top = body_top();
        if (i == heading_.row && top > scroll_.offset()) return true;
        return tops_[size_t(i + 1)] > top && tops_[size_t(i)] < scroll_.offset() + scroll_.view().h;
    }
    template<class Paint>
    void rows(Ui& ui, UiRect box, int count, int selected, bool reveal, Paint paint) {
        draw(ui, box, count, selected, reveal, [&](int) { return ui.row_height(); }, paint);
    }
    // Keep a read-only group's column labels in view until its last row scrolls away.
    struct PinnedHeading { int row, end; }; // end is exclusive
    template<class Height, class Paint>
    void draw(Ui& ui, UiRect box, int count, int selected, bool reveal, Height height, Paint paint,
              bool paper = true, PinnedHeading heading = {-1, 0}) {
        const float pitch = ui.row_height();
        tops_.resize(size_t(count) + 1);
        tops_[0] = 0;
        for (int i = 0; i < count; ++i) tops_[size_t(i + 1)] = tops_[size_t(i)] + height(i);
        scroll_.layout(box, tops_.back(), pitch);
        const bool pin = heading.row >= 0 && heading.row < heading.end && heading.end <= count;
        heading_ = pin ? heading : PinnedHeading{-1, 0};
        if ((reveal || (last_pitch_ && pitch != last_pitch_)) && selected >= 0 && selected < count) {
            int first = selected;
            if (pin && selected > heading.row && selected < heading.end) {
                const float top = tops_[size_t(selected)] - height(heading.row);
                scroll_.show(top, tops_[size_t(selected + 1)] - top);
            } else {
                while (first > 0 && height(first - 1) < pitch && tops_[size_t(selected + 1)] - tops_[size_t(first - 1)] <= box.h) --first;
                scroll_.show(tops_[size_t(first)], tops_[size_t(selected + 1)] - tops_[size_t(first)]);
            }
        }
        last_pitch_ = pitch;
        fields_.places.clear();
        MenuClip clip(ui, box);
        ui.fill(box.x, box.y, box.w, box.h, paper ? ui.palette().paper : ui.palette().dark);
        const float offset = scroll_.offset();
        const float top = body_top();
        for (int i = row_at(top); i < count && tops_[size_t(i)] < offset + box.h; ++i) {
            const UiRect r{box.x, box.y + tops_[size_t(i)] - offset, box.w, height(i)};
            paint(i, r, i == selected, i == pressed_);
        }
        if (top > offset) {
            const float h = height(heading.row);
            paint(heading.row, {box.x, box.y + (top - offset) - h, box.w, h}, false, false);
        }
        scroll_.draw(ui, paper);
    }
private:
    // The same first visible pixel for painting and for the focused row's help text.
    float body_top() const {
        const float offset = scroll_.offset();
        if (heading_.row < 0) return offset;
        const size_t row = size_t(heading_.row);
        const float end = tops_[size_t(heading_.end)];
        if (offset <= tops_[row] || offset >= end) return offset;
        return std::min(end, offset + (tops_[row + 1] - tops_[row]));
    }
    int row_at(float y) const {
        return std::max(0, int(std::upper_bound(tops_.begin(), tops_.end(), y) - tops_.begin()) - 1);
    }
    int pressed_ = -1;
    MenuFields fields_;
    MenuScroll scroll_;
    float last_pitch_ = 0;
    PinnedHeading heading_{-1, 0};
    std::vector<float> tops_;
};

// A read-only column with variable-length facts. Drawn compactly even for
// touch. Its scroll is independent of the list selecting the record.
class MenuInfo {
public:
    void reset() { scroll_.jump(0); }
    void tick(double dt) { scroll_.tick(dt); }
    bool input(const MenuAction& a) { return scroll_.input(a); }
    void page(int d) { scroll_.jump(scroll_.offset() + float(d) * scroll_.view().h * 0.8f); }
    void begin(UiRect area, std::string title) {
        area_ = area;
        heading_ = std::move(title);
        data_.clear();
    }
    void fact(std::string key, const std::string& value, bool warning = false) {
        if (value.empty()) return;
        const float width = std::max(36.0f, area_.w - label_width() - 30);
        for (auto& line : Ui::wrap(value, width * Ui::kBodyEm / 15)) {
            data_.push_back({std::move(key), std::move(line), warning});
            key.clear();
        }
    }
    void draw(Ui& ui) {
        const auto& p = ui.palette();
        const float head = heading_.empty() ? 0.0f : 35.0f;
        ui.fill(area_.x, area_.y, area_.w, area_.h, p.dark);
        if (head) {
            ui.fill(area_.x, area_.y, area_.w, head, p.chrome);
            ui.label({area_.x + 12, area_.y, area_.w - 24, head}, heading_, 18, p.ink, 0, FontFace::Title);
        }
        const UiRect r{area_.x, area_.y + head, area_.w, std::max(0.0f, area_.h - head)};
        const float pitch = 21, split = label_width();
        scroll_.layout(r, 10 + float(data_.size()) * pitch, pitch);
        MenuClip clip(ui, r);
        for (int i = std::max(0, scroll_.first() - 1); i < std::min(int(data_.size()), scroll_.end()); ++i) {
            const auto& item = data_[size_t(i)];
            const float y = scroll_.row(i).y + 5;
            ui.label({r.x + 12, y, split - 6, pitch}, item.key, 15, p.muted);
            ui.label({r.x + 12 + split, y, r.w - split - 25, pitch}, item.value, 15, item.warning ? Color{255,178,158} : p.ink);
        }
        scroll_.draw(ui);
    }
private:
    float label_width() const { return std::min(102.0f, area_.w * 0.34f); }
    struct Item { std::string key, value; bool warning; };
    std::vector<Item> data_;
    std::string heading_;
    UiRect area_;
    MenuScroll scroll_;
};

// Discard press/release pairs from the opening frame. The owner handles
// the confirmed action only after this modal has taken the whole update.
class MenuConfirm {
public:
    void ask(std::string title, std::string item, std::string verb) {
        title_ = std::move(title);
        message_ = std::move(item);
        verb_ = std::move(verb);
        yes_ = false;
        shown_ = false;
        scroll_ = {};
        cancel_ = accept_ = {};
    }
    bool active() const { return !verb_.empty(); }
    bool clickable(float x, float y) const { return cancel_.contains(x, y) || accept_.contains(x, y); }
    bool update(const MenuInput& m, std::span<const MenuAction> actions) {
        if (!shown_) return false;
        scroll_.tick(m.dt());
        if (m.horizontal() || m.vertical()) yes_ = !yes_;
        bool accept = m.pressed(PadButton::Cross) && yes_;
        bool cancel = m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle) || (m.pressed(PadButton::Cross) && !yes_);
        for (const auto& a : actions) {
            if (scroll_.input(a)) continue;
            if (a.kind == MenuAction::Kind::Back) cancel = true;
            if (a.kind == MenuAction::Kind::Click) {
                if (accept_.contains(a.x, a.y)) accept = true;
                if (cancel_.contains(a.x, a.y)) cancel = true;
            }
        }
        if (accept || cancel) verb_.clear();
        return accept && !cancel;
    }
    void draw(Ui& ui) {
        if (!active()) return;
        shown_ = true;
        menu_dialog(ui, title_, std::span(&message_, 1), "Cancel", verb_, yes_, cancel_, accept_, &scroll_);
    }
private:
    std::string title_, message_, verb_;
    UiRect cancel_, accept_;
    MenuScroll scroll_;
    bool yes_ = false, shown_ = false;
};

} // namespace gt3r
