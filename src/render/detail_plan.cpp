#include "render/detail_plan.h"

#include "render/gpu_context.h"
#include "render/gpu_model.h"

#include <algorithm>
#include <cmath>

namespace gt3r::render {

namespace {
std::vector<size_t> by_size(const std::vector<DetailCar>& cars) {
    std::vector<size_t> order(cars.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    // (a car that has the nearest model counts as a little larger: two side by side do not trade it)
    const auto size = [&](size_t i) { return cars[i].size * (cars[i].own ? 2.0f : 1.0f) * (cars[i].model_held ? 1.15f : 1.0f); };
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return size(a) > size(b); });
    return order;
}
} // namespace

bool share_models(std::vector<DetailCar>& cars, size_t& room, size_t margin) {
    bool out = false;
    for (size_t i : by_size(cars)) {
        DetailCar& c = cars[i];
        c.model = false;
        if (c.model_cost == 0 || out) continue;
        if (c.model_cost + (c.model_held ? 0 : margin) > room) {
            out = true; // (the smaller ones do not go before it)
            continue;
        }
        c.model = true;
        room -= c.model_cost;
    }
    return out;
}

bool share_rims(std::vector<DetailCar>& cars, size_t& room, size_t margin) {
    constexpr int kFinest = int(DetailCar::kRimGaps.size()) - 1;
    bool out = false;
    const std::vector<size_t> order = by_size(cars);
    for (DetailCar& c : cars) c.rim = -1;
    // Half the copies for every car, then all of them: the view's own car's down to the last gap, the others' to the one before.
    for (int step : {1, 0})
        for (size_t i : order) {
            DetailCar& c = cars[i];
            const int finest = c.own ? kFinest : kFinest - 1, most = finest - step;
            if (c.rim_cost[size_t(finest)] == 0 || (step == 0 && c.rim != finest - 1)) continue;
            const size_t has = c.rim >= 0 ? c.rim_cost[size_t(c.rim)] : 0;
            int g = most;
            for (; g > c.rim; --g) {
                const size_t more = c.rim_cost[size_t(g)] - std::min(has, c.rim_cost[size_t(g)]);
                if (more == 0 || more + (g <= c.rim_held ? 0 : margin) <= room) {
                    room -= more;
                    c.rim = g;
                    break;
                }
                out = true;
            }
        }
    return out;
}

DetailView::DetailView(const GpuContext& ctx, const View3D& target, const Vec3& eye_at, const Mat4& view, const Mat4& proj)
    : eye(eye_at),
      right{view.at(0, 0), view.at(0, 1), view.at(0, 2)},
      up{view.at(1, 0), view.at(1, 1), view.at(1, 2)},
      forward{-view.at(2, 0), -view.at(2, 1), -view.at(2, 2)},
      tan_x(1.0f / std::max(std::fabs(proj.at(0, 0)), 1e-3f)),
      tan_y(1.0f / std::max(std::fabs(proj.at(1, 1)), 1e-3f)),
      width(float(target.pixel_width())),
      height(float(target.pixel_height())),
      samples(ctx.gles() ? 1 : ctx.msaa()),
      rim_copies(ctx.spin_copies()) {}

bool DetailView::sees(const Vec3& at, float radius) const {
    const Vec3 d = at - eye;
    const float z = dot(d, forward);
    const auto inside = [&](float off, float t) { return std::fabs(off) <= std::max(z, 0.0f) * t + radius * std::sqrt(1 + t * t); };
    return z > -radius && inside(dot(d, right), tan_x) && inside(dot(d, up), tan_y);
}

void DetailPlan::begin(DetailBudget& budget, const DetailView& view, size_t last_triangles, size_t cars) {
    budget_ = &budget, view_ = view;
    room_ = room_at_first_ = budget.room(last_triangles > 0 ? last_triangles + rim_fill_ : 0);
    margin_ = budget.budget() / 32;
    wants_more_ = false;
    cars_.resize(cars);
    for (DetailCar& c : cars_) {
        const DetailCar was = c;
        c = {};
        c.model_held = was.model, c.rim_held = was.rim, c.fewest = view.far_copies();
    }
    ranges_.assign(cars, {});
}

void DetailPlan::stop() {
    budget_ = nullptr;
    cars_.clear(), ranges_.clear();
    rim_fill_ = 0;
}

void DetailPlan::car(size_t i, float size, bool own, bool near_level, size_t nearest_triangles, size_t level_triangles) {
    if (i >= cars_.size()) return;
    DetailCar& c = cars_[i];
    c.size = size, c.own = own;
    if (near_level && view_.rim_copies) c.fewest = std::max(view_.samples, DetailCar::kFewestNear);
    if (nearest_triangles > 0 || level_triangles > 0)
        c.model_cost = nearest_triangles > level_triangles ? nearest_triangles - level_triangles : 1;
}

void DetailPlan::share_models() { wants_more_ = render::share_models(cars_, room_, margin_); }

void DetailPlan::add_items(size_t i, size_t first, size_t end) {
    if (active() && i < ranges_.size()) ranges_[i] = {first, end};
}

void DetailPlan::finish(std::vector<DrawItem>& items) {
    if (!active()) return;
    constexpr size_t kGaps = DetailCar::kRimGaps.size();
    struct Fill {
        size_t fewest = 0;                // at the fewest copies
        std::array<size_t, kGaps> more{}; // over them, at each gap
    };
    std::vector<Fill> fills(cars_.size());
    const float half_w = 0.5f * view_.width, half_h = 0.5f * view_.height;
    const float sx = half_w / view_.tan_x, sy = half_h / view_.tan_y; // (a unit's pixels at depth 1)
    for (size_t i = 0; i < cars_.size() && view_.rim_copies; ++i)
        for (size_t k = ranges_[i].first; k < std::min(ranges_[i].end, items.size()); ++k) {
            const DrawItem& it = items[k];
            if (it.spin_turn == 0 || !it.model) continue;
            for (const GpuModel::MeshInfo& mesh : it.model->meshes()) {
                if (mesh.lod != it.lod) continue;
                const Mat4 at = it.transform * mesh.transform;
                const float r = mesh.radius * length(Vec3{at.at(0, 0), at.at(1, 0), at.at(2, 0)});
                const Vec3 c = at.transform_point(mesh.center), d = c - view_.eye;
                const float depth = dot(d, view_.forward);
                if (!view_.sees(c, r) || depth - r <= 1e-3f) continue;
                size_t triangles = 0;
                for (const scene::Primitive& p : mesh.primitives) triangles += p.index_count / 3;
                // The part of it in the picture, narrower the more it is seen from its edge (its axle is its x axis).
                const auto inside = [](float mid, float reach, float half) {
                    return std::max(std::min(mid + reach, half) - std::max(mid - reach, -half), 0.0f);
                };
                const float px = r / depth * sx;
                const float wide = inside(dot(d, view_.right) / depth * sx, px, half_w);
                const float high = inside(dot(d, view_.up) / depth * sy, r / depth * sy, half_h);
                const Vec3 axle{it.transform.at(0, 0), it.transform.at(1, 0), it.transform.at(2, 0)};
                const float facing = std::fabs(dot(axle, d)) / std::max(length(axle) * length(d), 1e-6f);
                const size_t fill = size_t(0.785f * wide * high * std::max(facing, 0.25f) / DetailBudget::kRimPixels);
                const int fewest = cars_[i].fewest;
                fills[i].fewest += fill * size_t(fewest);
                for (size_t g = 0; g < kGaps; ++g) {
                    const float spread = px * std::fabs(it.spin_turn);
                    const int n = std::min(spin_copy_count(spread, px, view_.samples, DetailCar::kRimGaps[g]),
                                           cars_[i].most_copies());
                    const size_t more = size_t(std::max(n, fewest) - fewest);
                    cars_[i].rim_cost[g] += (triangles + fill) * more;
                    fills[i].more[g] += fill * more;
                }
            }
        }
    wants_more_ = share_rims(cars_, room_, margin_) || wants_more_;
    rim_fill_ = 0;
    constexpr float kNoMore = 1.0e4f; // (a gap no rim reaches: the fewest copies)
    for (size_t i = 0; i < cars_.size(); ++i) {
        const DetailCar& c = cars_[i];
        rim_fill_ += fills[i].fewest + (c.rim >= 0 ? fills[i].more[size_t(c.rim)] : 0);
        for (size_t k = ranges_[i].first; k < std::min(ranges_[i].end, items.size()); ++k)
            if (DrawItem& it = items[k]; it.spin_turn != 0) {
                it.spin_copy_gap = c.rim < 0 ? kNoMore : DetailCar::kRimGaps[size_t(c.rim)];
                it.spin_copy_least = c.fewest, it.spin_copy_most = c.most_copies();
            }
    }
    budget_->planned(room_at_first_ - room_, wants_more_);
    budget_ = nullptr;
}

} // namespace gt3r::render
