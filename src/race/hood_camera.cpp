#include "race/hood_camera.h"

#include "race/custom_cameras.h"
#include "race/replay_cameras.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>
#include <vector>

namespace gt3r::race {

namespace {

constexpr float kForwardMin = -kHoodForward, kForwardMax = kHoodForward, kForwardStep = 0.05f;
constexpr float kHeightMin = kHoodHeightMin, kHeightMax = kHoodHeightMax;
constexpr float kLateralMax = kHoodLateral;

constexpr float kMountBack = 0.30f;
constexpr float kBodyFront = 0.25f;
constexpr float kBodyRear = 0.55f;
constexpr float kStripHalf = 0.20f;
constexpr float kClearance = 0.40f;

// The roof seat (find_roof): the centre strip's height profile over this band of the body's length
// (from the front) in kRoofStep slices, from faces flatter than 60 degrees (an aerial or a pillar
// is steep: the Delta HF Integrale rally car's reaches 1.1 m over its roof). A slice standing more
// than kRoofSpike over the profile's running median (kRoofWindow long) is a fitting on the roof,
// not the roof (vents and mounts: the Impreza rally car's stand 0.3-0.4 m up), and reads as that
// median. The roof's top is the profile's highest slice in the band's middle (a rear spoiler at the
// band's end is not the roof: the New Beetle's stands 0.22 m over it). Its front edge, the
// windshield header, is the frontmost slice within kRoofNear of the top from which the surface stays
// flatter than kRoofSlope, up or down, for kRoofAhead (a short flat kink in a windshield is not the
// roof): looked for from the front, so an intake on the roof's rear (the JGTC NSX's) doesn't pull
// the seat back. A windshield raked flatter than kRoofSlope passes for roof: the XJ220's (about 15
// degrees) seats it 0.25 m forward, on the glass. (The glass scene::kGlass marks reaches too far
// back on some bodies, the RX-7's and RX-8's, to start from its end.) Cut-out and unlit primitives
// aren't roof (an unlit pane stands 0.4 m over the Impreza rally car's roof, never drawn in a race).
constexpr float kRoofBandFront = 0.25f, kRoofBandRear = 0.75f;
constexpr float kRoofTopFront = 0.30f, kRoofTopRear = 0.65f;
constexpr float kRoofFlat = 0.5f;   // |normal.y| over |normal| at least this (cos 60 degrees)
constexpr float kRoofStep = 0.02f;  // metres
constexpr float kRoofWindow = 0.30f; // metres
constexpr float kRoofSpike = 0.03f; // metres
constexpr float kRoofSlope = 0.364f; // tan 20 degrees
constexpr float kRoofNear = 0.25f;  // metres under the top
constexpr float kRoofAhead = 0.25f; // metres

constexpr float kDeg = 3.14159265f / 180.0f;
constexpr float kTiltMargin = 20.0f * kDeg;
constexpr float kTiltMax = 22.0f * kDeg;
constexpr float kTiltDepth = 0.1f;

int mount_index(float forward_offset) {
    return std::clamp(int(std::lround((std::clamp(forward_offset, kForwardMin, kForwardMax) - kForwardMin) / kForwardStep)),
                      0, int(HoodCameraProfile::kMountCount) - 1);
}

struct Tri {
    render::Vec3 a, b, c;
    u32 flags = 0; // the primitive's scene::PrimitiveFlags
};

// A triangle clipped by up to six planes (four, then two per roof slice), in fixed arrays: the profile clips
// every body triangle for every mount, and a std::vector per clip allocated each time. A clip keeps the
// inside points and adds one per crossing (at most 1.5 times its input), so 3 -> 4 -> 6 -> 9 -> 13 -> 19
// -> 28 stays within 48 whatever the rounding.
struct Poly {
    render::Vec3 v[48];
    int n = 0;
};

// The part of `in` where dot(v, n) + d >= 0.
void clip(const Poly& in, Poly& out, const render::Vec3& n, float d) {
    out.n = 0;
    if (in.n == 0) return;
    render::Vec3 a = in.v[in.n - 1];
    float da = render::dot(a, n) + d;
    for (int i = 0; i < in.n; ++i) {
        const render::Vec3& b = in.v[i];
        const float db = render::dot(b, n) + d;
        if ((da >= 0) != (db >= 0)) out.v[out.n++] = a + (b - a) * (da / (da - db));
        if (db >= 0) out.v[out.n++] = b;
        a = b, da = db;
    }
}

bool skip_mesh(const scene::Mesh& m) {
    return m.lod != 0 || m.name.rfind("wheel_", 0) == 0 || m.name.rfind("node", 0) == 0;
}

bool skip_primitive(const scene::Primitive& p) {
    return (p.flags & (scene::kEnvironmentMap | scene::kAdditive | scene::kDepthOnly)) != 0;
}

bool finite(const render::Vec3& v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }

// The roof seat (see kRoofBandFront): profile.roof_eye and roof_valid.
void find_roof(const std::vector<Tri>& tris, float front_z, float length, float strip, HoodCameraProfile& profile) {
    const float r_lo = front_z + kRoofBandFront * length, r_hi = front_z + kRoofBandRear * length;
    const int n = std::max(1, int(std::ceil((r_hi - r_lo) / kRoofStep)));
    constexpr float kNone = -std::numeric_limits<float>::infinity();
    // Each slice's highest flat point, and the frontmost point within kRoofSpike of it.
    std::vector<float> h(size_t(n), kNone), front(size_t(n), 0.0f);
    Poly p, q, r, t;
    for (const Tri& tri : tris) {
        if (tri.flags & (scene::kAlphaTest | scene::kUnlit)) continue;
        const render::Vec3 nrm = render::cross(tri.b - tri.a, tri.c - tri.a);
        if (std::fabs(nrm.y) < kRoofFlat * render::length(nrm)) continue;
        p.v[0] = tri.a, p.v[1] = tri.b, p.v[2] = tri.c, p.n = 3;
        clip(p, q, {1, 0, 0}, strip);
        clip(q, p, {-1, 0, 0}, strip);
        clip(p, q, {0, 0, 1}, -r_lo);
        clip(q, p, {0, 0, -1}, r_hi);
        if (p.n < 3) continue;
        float z0 = FLT_MAX, z1 = -FLT_MAX;
        for (int k = 0; k < p.n; ++k) z0 = std::min(z0, p.v[k].z), z1 = std::max(z1, p.v[k].z);
        const int i0 = std::clamp(int((z0 - r_lo) / kRoofStep), 0, n - 1), i1 = std::clamp(int((z1 - r_lo) / kRoofStep), 0, n - 1);
        for (int i = i0; i <= i1; ++i) {
            const float s0 = r_lo + float(i) * kRoofStep;
            clip(p, r, {0, 0, 1}, -s0);
            clip(r, t, {0, 0, -1}, s0 + kRoofStep);
            for (int k = 0; k < t.n; ++k) {
                const render::Vec3& v = t.v[k];
                if (v.y > h[size_t(i)] + kRoofSpike) front[size_t(i)] = v.z;
                else if (v.y >= h[size_t(i)] - kRoofSpike) front[size_t(i)] = std::min(front[size_t(i)], v.z);
                h[size_t(i)] = std::max(h[size_t(i)], v.y);
            }
        }
    }
    // Fittings on the roof read as the running median.
    const int half = int(kRoofWindow / kRoofStep / 2);
    std::vector<float> roof = h, win;
    for (int i = 0; i < n; ++i) {
        if (h[size_t(i)] == kNone) continue;
        win.clear();
        for (int j = std::max(0, i - half); j <= std::min(n - 1, i + half); ++j)
            if (h[size_t(j)] != kNone) win.push_back(h[size_t(j)]);
        std::nth_element(win.begin(), win.begin() + win.size() / 2, win.end());
        const float median = win[win.size() / 2];
        if (h[size_t(i)] > median + kRoofSpike) roof[size_t(i)] = median, front[size_t(i)] = r_lo + float(i) * kRoofStep;
    }
    // The top in the band's middle, then the header: from the front, the first slice near the top
    // with a gentle surface ahead of it (behind it, towards the rear).
    const int t0 = std::clamp(int((front_z + kRoofTopFront * length - r_lo) / kRoofStep), 0, n - 1);
    const int t1 = std::clamp(int((front_z + kRoofTopRear * length - r_lo) / kRoofStep), 0, n - 1);
    int at = -1;
    for (int i = t0; i <= t1; ++i)
        if (roof[size_t(i)] != kNone && (at < 0 || roof[size_t(i)] > roof[size_t(at)])) at = i;
    if (at < 0) return; // no roof in the band
    const float top = roof[size_t(at)];
    const int ahead = std::max(1, int(std::lround(kRoofAhead / kRoofStep)));
    for (int i = 0; i < at; ++i) {
        if (roof[size_t(i)] == kNone || roof[size_t(i)] < top - kRoofNear) continue;
        bool gentle = true;
        for (int j = i + 1; j <= std::min(i + ahead, n - 1) && gentle; ++j)
            gentle = roof[size_t(j)] != kNone &&
                     std::fabs(roof[size_t(j)] - roof[size_t(i)]) <= kRoofSlope * kRoofStep * float(j - i);
        if (gentle) {
            at = i;
            break;
        }
    }
    profile.roof_eye = {0, roof[size_t(at)] + kRoofClearance, front[size_t(at)] + kRoofBehind};
    profile.roof_valid = true;
}

} // namespace

HoodCameraProfile make_hood_camera_profile(const scene::Model& body, float wheelbase) {
    HoodCameraProfile profile;
    std::vector<Tri> tris;
    for (const scene::Mesh& m : body.meshes) {
        if (skip_mesh(m)) continue;
        const render::Mat4 at = render::Mat4::from(m.transform);
        for (const scene::Primitive& p : m.primitives) {
            if (skip_primitive(p)) continue;
            const size_t end = std::min(m.indices.size(), size_t(p.first_index) + p.index_count);
            for (size_t i = p.first_index; i + 2 < end; i += 3) {
                render::Vec3 v[3];
                bool ok = true;
                for (int k = 0; k < 3; ++k) {
                    const u32 index = m.indices[i + k];
                    if (index >= m.vertices.size()) {
                        ok = false;
                        break;
                    }
                    const scene::Vertex& sv = m.vertices[index];
                    v[k] = at.transform_point({sv.pos[0], sv.pos[1], sv.pos[2]});
                    if (!finite(v[k])) ok = false;
                }
                if (!ok) continue;
                const render::Vec3 e1 = v[1] - v[0], e2 = v[2] - v[0];
                const render::Vec3 n = render::cross(e1, e2);
                const float area2 = render::dot(n, n);
                if (!std::isfinite(area2) || area2 <= 1e-12f) continue;
                tris.push_back({v[0], v[1], v[2], p.flags});
            }
        }
    }
    if (tris.empty()) return profile;
    render::Vec3 lo{FLT_MAX, FLT_MAX, FLT_MAX}, hi{-FLT_MAX, -FLT_MAX, -FLT_MAX};
    for (const Tri& t : tris)
        for (const render::Vec3& v : {t.a, t.b, t.c}) {
            lo.x = std::min(lo.x, v.x), lo.y = std::min(lo.y, v.y), lo.z = std::min(lo.z, v.z);
            hi.x = std::max(hi.x, v.x), hi.y = std::max(hi.y, v.y), hi.z = std::max(hi.z, v.z);
        }
    const float front_z = lo.z, length = hi.z - lo.z, width = hi.x - lo.x;
    if (!std::isfinite(length) || !std::isfinite(width) || !(length > 0) || !(width > 0)) return profile;
    const float wb = std::isfinite(wheelbase) && wheelbase > 0 ? wheelbase
                                                             : std::clamp(0.6f * length, 0.5f, 4.0f);
    const float z_lo = front_z + kBodyFront * length, z_hi = front_z + kBodyRear * length;
    const float base = std::clamp(-kMountBack * wb, z_lo, z_hi);
    const float strip = kStripHalf * width;
    const float tx = std::tan(55.0f * 0.5f * kDeg) * (16.0f / 9.0f) *
                     ((640.0f / 448.0f) / (ReplayDirector::kYScale * 4.0f / 3.0f));
    for (size_t i = 0; i < HoodCameraProfile::kMountCount; ++i) {
        const float offset = kForwardMin + float(i) * kForwardStep;
        const float z = std::clamp(base - offset, z_lo, z_hi);
        float top = -std::numeric_limits<float>::infinity();
        Poly p, q;
        for (const Tri& t : tris) {
            p.v[0] = t.a, p.v[1] = t.b, p.v[2] = t.c, p.n = 3;
            clip(p, q, {1, 0, 0}, strip);
            clip(q, p, {-1, 0, 0}, strip);
            clip(p, q, {0, 0, 1}, -front_z);
            clip(q, p, {0, 0, -1}, z);
            for (int k = 0; k < p.n; ++k) top = std::max(top, p.v[k].y);
        }
        profile.surface_y[i] = top;
        profile.eyes[i] = {0, top + kClearance, z};
    }
    for (size_t i = 0; i < HoodCameraProfile::kMountCount; ++i) {
        if (std::isfinite(profile.surface_y[i])) continue;
        float best = hi.y;
        size_t bd = HoodCameraProfile::kMountCount;
        for (size_t j = 0; j < HoodCameraProfile::kMountCount; ++j)
            if (std::isfinite(profile.surface_y[j]))
                if (const size_t d = i > j ? i - j : j - i; d < bd) bd = d, best = profile.surface_y[j];
        profile.surface_y[i] = best;
        profile.eyes[i].y = best + kClearance;
    }
    for (size_t i = 0; i < HoodCameraProfile::kMountCount; ++i) {
        const render::Vec3 eye = profile.eyes[i];
        float alpha = std::numeric_limits<float>::infinity();
        Poly p, q;
        for (const Tri& t : tris) {
            p.v[0] = t.a, p.v[1] = t.b, p.v[2] = t.c, p.n = 3;
            clip(p, q, {0, 0, -1}, eye.z - kTiltDepth);
            clip(q, p, {-1, 0, -tx}, tx * eye.z);
            clip(p, q, {1, 0, -tx}, tx * eye.z);
            for (int k = 0; k < q.n; ++k)
                if (const float a = std::atan2(eye.y - q.v[k].y, eye.z - q.v[k].z); std::isfinite(a) && a >= 0)
                    alpha = std::min(alpha, a);
        }
        profile.pitch_down[i] = std::isfinite(alpha) ? std::clamp(alpha - kTiltMargin, 0.0f, kTiltMax) : 0.0f;
    }
    find_roof(tris, front_z, length, strip, profile);
    profile.bounds_min = lo, profile.bounds_max = hi;
    profile.valid = true;
    return profile;
}

render::Vec3 hood_camera_eye(const HoodCameraProfile& profile, const sim::VehicleSetup& setup,
                             const CustomCamera& cam) {
    const float forward = std::isfinite(cam.offset.z) ? cam.offset.z : 0.0f;
    const float height = std::isfinite(cam.offset.y) ? std::clamp(cam.offset.y, kHeightMin, kHeightMax) : 0.0f;
    const float side = std::isfinite(cam.offset.x) ? std::clamp(cam.offset.x, -kLateralMax, kLateralMax) : 0.0f;
    if (profile.valid) {
        render::Vec3 eye = profile.eyes[size_t(mount_index(forward))];
        eye.x += side, eye.y += height;
        return eye;
    }
    const auto sane = [](float v, float fallback, float lo, float hi) {
        return std::isfinite(v) && v > 0 ? std::clamp(v, lo, hi) : fallback;
    };
    const float length = sane(setup.length, 4.5f, 1.0f, 12.0f);
    const float height0 = sane(setup.height, 1.35f, 0.3f, 4.0f);
    const float wb = sane(setup.wheelbase, 0.6f * length, 0.5f, length);
    const float front = -0.55f * length;
    const float z_lo = front + kBodyFront * length, z_hi = front + kBodyRear * length;
    const float base = std::clamp(-kMountBack * wb, z_lo, z_hi);
    const float top = std::clamp(0.55f * height0, 0.30f, 1.20f);
    return {side, top + kClearance + height, std::clamp(base - forward, z_lo, z_hi)};
}

float hood_camera_pitch(const HoodCameraProfile& profile, const CustomCamera& cam) {
    if (!profile.valid) return 0.0f;
    const float forward = std::isfinite(cam.offset.z) ? cam.offset.z : 0.0f;
    return profile.pitch_down[size_t(mount_index(forward))];
}

render::Vec3 roof_camera_eye(const HoodCameraProfile& profile, const sim::VehicleSetup& setup,
                             const CustomCamera& cam) {
    const auto nudge = [](float v, float lo, float hi) { return std::isfinite(v) ? std::clamp(v, lo, hi) : 0.0f; };
    const render::Vec3 n{nudge(cam.offset.x, -kRoofLateral, kRoofLateral), nudge(cam.offset.y, kRoofHeightMin, kRoofHeightMax),
                         nudge(cam.offset.z, -kRoofForward, kRoofForward)};
    if (profile.valid && profile.roof_valid) return profile.roof_eye + n;
    // No mesh: the roof at the setup's height over the body origin (which sits the ride height
    // up), its front edge a little ahead of the middle.
    const auto sane = [](float v, float fallback, float lo, float hi) {
        return std::isfinite(v) && v > 0 ? std::clamp(v, lo, hi) : fallback;
    };
    const float length = sane(setup.length, 4.5f, 1.0f, 12.0f);
    const float height = sane(setup.height, 1.35f, 0.3f, 4.0f);
    const float q = sane(setup.wheels[0].ride_height, 0.13f, 0.0f, 1.0f);
    return render::Vec3{0, height - q + kRoofClearance, -0.05f * length + kRoofBehind} + n;
}

} // namespace gt3r::race
