#include "app/online_race_ui.h"

#include <algorithm>
#include <cmath>

namespace gt3r {

namespace {

constexpr float kFar = 150, kFade = 40, kRowH = 12;

// Text over the race's picture: its dark copy under it.
void shadowed(Ui& ui, float x, float y, const std::string& s, Color c) {
    ui.text(x + 1, y + 1, s, Color{0, 0, 0, u8(c.a * 3 / 4)});
    ui.text(x, y, s, c);
}

} // namespace

OnlineRaceLabel online_race_label(size_t car, const render::Vec3& at, const render::Mat4& view, const render::Mat4& proj, const SDL_FRect& rect) {
    OnlineRaceLabel l;
    l.car = car;
    const render::Vec3 v = view.transform_point(at);
    l.distance = -v.z;
    if (v.z > -1.0f) return l;
    const float x = v.x * proj.at(0, 0) / -v.z, y = v.y * proj.at(1, 1) / -v.z;
    l.seen = std::fabs(x) < 1.05f && std::fabs(y) < 1.0f;
    l.x = rect.x + rect.w * 0.5f * (1 + x), l.y = rect.y + rect.h * 0.5f * (1 - y);
    return l;
}

void draw_online_names(Ui& ui, const std::vector<OnlineRaceCar>& cars, std::vector<OnlineRaceLabel> labels) {
    std::stable_sort(labels.begin(), labels.end(), [](const OnlineRaceLabel& a, const OnlineRaceLabel& b) { return a.distance > b.distance; });
    for (const OnlineRaceLabel& l : labels) {
        if (!l.seen || l.car >= cars.size() || l.distance > kFar) continue;
        const OnlineRaceCar& c = cars[l.car];
        if (c.ours || c.retired) continue;
        const float fade = std::clamp((kFar - l.distance) / kFade, 0.0f, 1.0f);
        const float w = Ui::text_width(c.name) + 8;
        const u8 a = u8((c.ghost ? 110 : 220) * fade);
        ui.fill_round(l.x - w / 2, l.y - 13, w, 13, 3, Color{0, 0, 0, u8(a / 2)});
        ui.text(l.x - w / 2 + 4, l.y - 12, c.name, Color{255, 255, 255, a});
    }
}

int online_list_first(int count, int ours, int rows) {
    if (count <= rows) return 0;
    return std::clamp(ours - rows / 2, 0, count - rows);
}

void draw_online_list(Ui& ui, const std::vector<OnlineRaceCar>& cars, const std::vector<size_t>& order, float right, float top, int rows) {
    int ours = 0;
    for (size_t k = 0; k < order.size(); ++k)
        if (order[k] < cars.size() && cars[order[k]].ours) ours = int(k);
    const int first = online_list_first(int(order.size()), ours, rows);
    float y = top;
    for (int k = first; k < int(order.size()) && k < first + rows; ++k) {
        if (order[size_t(k)] >= cars.size()) continue;
        const OnlineRaceCar& c = cars[order[size_t(k)]];
        const Color color = c.retired ? Color{150, 150, 150, 160} : c.ours ? Color{255, 214, 90, 235} : Color{255, 255, 255, 220};
        std::string line = std::to_string(k + 1) + "  " + Ui::elide(c.name, 92);
        if (c.letter) line += std::string("  ") + c.letter;
        if (c.retired) line += "  out";
        else if (c.finished) line += "  finished";
        else if (!c.note.empty()) line += "  (" + c.note + ")";
        shadowed(ui, right - Ui::text_width(line), y, line, color);
        y += kRowH;
    }
}

} // namespace gt3r
