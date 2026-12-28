#pragma once

#include <algorithm>

namespace gt3r::rules {

// A neutral profile leaves the title's own driving line, plan, braking and traffic logic intact.
struct Driving {
    int speed = 100, braking = 100, edge = 0, kerbs = 100, care = 100;
    bool operator==(const Driving&) const = default;
};

enum class Surface { Road, Kerb, Outside };

// Probe across the target line, in metres, with positive and negative offsets along the
// same normal. Only move the aim point when there is space on the other side. A narrow
// road, an invalid segment or equal pressure from both edges leaves the native line alone.
template <class Probe>
float line_offset(const Driving& d, float half_width, Probe probe) {
    if (!d.edge && d.kerbs == 100) return 0;
    const float margin = std::clamp(half_width, .25f, 2.f) + float(d.edge) * .01f;
    auto pressure = [&](float side) {
        const auto outer = probe(side * margin);
        if (outer == Surface::Road || (outer == Surface::Kerb && d.kerbs == 100)) return 0.f;
        const float scale = outer == Surface::Kerb ? float(100 - d.kerbs) * .01f : 1.f;
        // Estimate the road boundary with at most three more triangle queries.
        float lo = 0, hi = margin;
        for (int i = 0; i < 3; ++i) {
            const float mid = .5f * (lo + hi);
            const auto at = probe(side * mid);
            if (at == Surface::Outside || (outer == Surface::Kerb && at == Surface::Kerb)) hi = mid;
            else lo = mid;
        }
        return scale * (margin - lo);
    };
    return std::clamp(pressure(-1.f) - pressure(1.f), -3.f, 3.f);
}

} // namespace gt3r::rules
