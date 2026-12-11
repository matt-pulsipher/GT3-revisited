#include "race/car_lamp_list.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace gt3r::race {

namespace {

using render::Vec3;

// The glTF frame (the car facing +Z, the origin on the ground) to the car's (the nose towards -Z, the
// origin `ground` metres up) and back: a half turn about +Y and the drop. A lamp's viewing axis points
// into the car, against the way it shines.
Vec3 point_to_car(const std::array<float, 3>& p, float ground) { return {-p[0], p[1] - ground, -p[2]}; }
std::array<float, 3> point_to_gltf(const Vec3& p, float ground) { return {-p.x, p.y + ground, -p.z}; }
Vec3 faces_to_axis(const std::array<float, 3>& f) { return {f[0], -f[1], f[2]}; }
std::array<float, 3> axis_to_faces(const Vec3& v) { return {v.x, -v.y, v.z}; }
Vec3 across_to_car(const std::array<float, 3>& a) { return {-a[0], a[1], -a[2]}; }
std::array<float, 3> across_to_gltf(const Vec3& a) { return {-a.x, a.y, -a.z}; }

Vec3 unit(Vec3 v) {
    const float n = length(v);
    return n > 0 ? v * (1 / n) : v;
}

// A lamp moved to the car's other side: its place, test point and viewing axis mirrored in x = 0; its
// width's direction mirrored and turned back to point the same way across the car.
LampDef mirrored(LampDef d) {
    d.rec.pos.x = -d.rec.pos.x, d.rec.test.x = -d.rec.test.x, d.rec.view_axis.x = -d.rec.view_axis.x;
    d.rec.xaxis.y = -d.rec.xaxis.y, d.rec.xaxis.z = -d.rec.xaxis.z;
    return d;
}

float dist2(const Vec3& a, const Vec3& b) {
    const Vec3 d = a - b;
    return dot(d, d);
}

// The lamp of `list` nearest `p`, turned to p's side when its mirror image is nearer.
std::optional<LampDef> nearest(const std::vector<LampDef>& list, const Vec3& p) {
    std::optional<LampDef> best;
    float best_d = std::numeric_limits<float>::max();
    for (const LampDef& d : list) {
        const Vec3 m{-d.rec.pos.x, d.rec.pos.y, d.rec.pos.z};
        const float a = dist2(p, d.rec.pos), b = dist2(p, m);
        if (a <= b && a < best_d) best_d = a, best = d;
        else if (b < a && b < best_d) best_d = b, best = mirrored(d);
    }
    return best;
}

std::optional<double> number(std::string_view s) {
    if (s.empty() || s.size() > 40) return std::nullopt;
    const std::string t(s);
    char* end = nullptr;
    const double v = std::strtod(t.c_str(), &end);
    if (!end || *end || !std::isfinite(v)) return std::nullopt;
    return v;
}

std::vector<std::string_view> split(std::string_view s, bool commas) {
    std::vector<std::string_view> out;
    size_t i = 0;
    while (i <= s.size()) {
        size_t j = i;
        if (commas) {
            while (j < s.size() && s[j] != ',') ++j;
            out.push_back(s.substr(i, j - i));
            i = j + 1;
        } else {
            while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
            if (i >= s.size()) break;
            j = i;
            while (j < s.size() && s[j] != ' ' && s[j] != '\t') ++j;
            out.push_back(s.substr(i, j - i));
            i = j;
        }
    }
    return out;
}

std::string text(float v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.9g", v == 0 ? 0.0 : double(v)); // (nine digits read back to the same float; -0 as 0)
    return b;
}
std::string text(const std::array<float, 3>& v) { return text(v[0]) + " " + text(v[1]) + " " + text(v[2]); }

} // namespace

LampDefs lamp_defs(const CarLampSet& set) {
    LampDefs out;
    const std::vector<CarLampRecord>* const lists[3] = {&set.head, &set.tail, &set.brake};
    for (size_t l = 0; l < 3; ++l)
        for (const CarLampRecord& r : *lists[l]) out[l].push_back({r});
    return out;
}

void to_lamp_set(const LampDefs& defs, CarLampSet& set) {
    std::vector<CarLampRecord>* const lists[3] = {&set.head, &set.tail, &set.brake};
    for (size_t l = 0; l < 3; ++l) {
        lists[l]->clear();
        for (const LampDef& d : defs[l]) lists[l]->push_back(d.rec);
    }
}

int parse_lamps_key(ModLamps& out, std::string_view key, std::string_view value, std::string* error) {
    auto fail = [&](const std::string& m) {
        if (error) *error = "[lamps] " + std::string(key) + ": " + m;
        return -1;
    };
    int list = -1;
    bool scale_key = false;
    for (int i = 0; i < 3; ++i) {
        if (key == kLampListNames[i]) list = i;
        else if (key == std::string(kLampListNames[i]) + "_scale") list = i, scale_key = true;
    }
    if (list < 0) return 0;
    const std::vector<std::string_view> all = split(value, false);
    auto nums = [&](const std::vector<std::string_view>& w, size_t at, size_t n, float limit, std::array<float, 3>& v) -> std::optional<std::string> {
        if (at + n > w.size()) return "'" + std::string(at ? w[at - 1] : "") + "' wants " + std::to_string(n) + " numbers";
        for (size_t k = 0; k < n; ++k) {
            const std::optional<double> x = number(w[at + k]);
            if (!x || std::fabs(*x) > limit) return "bad number '" + std::string(w[at + k]) + "'";
            v[k] = float(*x);
        }
        return std::nullopt;
    };
    if (scale_key) {
        std::array<float, 3> v{};
        if (all.empty() || all.size() > 2) return fail("one or two sizes (1 = the course's)");
        if (auto e = nums(all, 0, all.size(), 100, v)) return fail(*e);
        if (v[0] <= 0 || (all.size() == 2 && v[1] <= 0)) return fail("sizes above 0");
        out.scale[size_t(list)] = std::array<float, 2>{v[0], all.size() == 2 ? v[1] : v[0]};
        return 1;
    }
    std::vector<LampSpec> lamps;
    if (!all.empty())
        for (std::string_view group : split(value, true)) {
            const std::vector<std::string_view> w = split(group, false);
            if (w.empty()) return fail("a lamp with no point (two commas together?)");
            const size_t first = lamps.size();
            size_t i = 0;
            while (i < w.size()) {
                if (number(w[i])) { // a lamp's point (and in a list of bare numbers, each next one)
                    LampSpec s;
                    if (auto e = nums(w, i, 3, 20, s.pos)) return fail(*e + " (a point is x y z in metres)");
                    lamps.push_back(s), i += 3;
                    continue;
                }
                if (lamps.size() == first) return fail("a lamp starts with its point, not '" + std::string(w[i]) + "'");
                LampSpec& s = lamps.back();
                const std::string f(w[i++]);
                std::array<float, 3> v{};
                if (f == "faces" || f == "across" || f == "test" || f == "color") {
                    const float limit = f == "test" ? 20.0f : f == "color" ? 16.0f : std::numeric_limits<float>::max();
                    if (auto e = nums(w, i, 3, limit, v)) return fail(*e);
                    i += 3;
                    if (f == "color" && (v[0] < 0 || v[1] < 0 || v[2] < 0)) return fail("color: not below 0");
                    if ((f == "faces" || f == "across") && v[0] == 0 && v[1] == 0 && v[2] == 0) return fail(f + ": not 0 0 0");
                    (f == "faces" ? s.faces : f == "across" ? s.across : f == "test" ? s.test : s.color) = v;
                } else if (f == "scale") {
                    const size_t n = i + 1 < w.size() && number(w[i + 1]) && (i + 2 >= w.size() || !number(w[i + 2])) ? 2 : 1;
                    if (auto e = nums(w, i, n, 100, v)) return fail(*e);
                    i += n;
                    if (v[0] <= 0 || (n == 2 && v[1] <= 0)) return fail("scale: above 0");
                    s.scale = std::array<float, 2>{v[0], n == 2 ? v[1] : v[0]};
                } else if (f == "ring") {
                    const size_t n = i + 1 < w.size() && number(w[i + 1]) && (i + 2 >= w.size() || !number(w[i + 2])) ? 2 : 1;
                    if (auto e = nums(w, i, n, 32, v)) return fail(*e);
                    i += n;
                    if (v[0] <= 0 || v[0] > 2) return fail("ring: a radius above 0, at most 2 (metres)");
                    if (n == 2 && (v[1] < 3 || v[1] > 32 || v[1] != std::floor(v[1]))) return fail("ring: 3 to 32 segments");
                    s.ring = std::pair<float, int>{v[0], n == 2 ? int(v[1]) : 12};
                } else if (f == "power" || f == "fade" || f == "spoiler" || f == "glow") {
                    if (auto e = nums(w, i, 1, 32, v)) return fail(*e);
                    ++i;
                    if (v[0] < 0 || v[0] != std::floor(v[0])) return fail(f + ": a whole number");
                    if (f == "power") s.power = int(v[0]);
                    else if (v[0] > 1) return fail(f + ": 0 or 1");
                    else (f == "fade" ? s.fade : f == "spoiler" ? s.spoiler : s.glow) = v[0] != 0;
                } else if (f == "flash") {
                    if (auto e = nums(w, i, 2, 60, v)) return fail(*e);
                    i += 2;
                    if (v[0] < 0 || v[0] > 2 || v[0] != std::floor(v[0])) return fail("flash: pattern 0, 1 or 2");
                    s.flash = std::pair<int, float>{int(v[0]), v[1]};
                } else {
                    return fail("unknown '" + f + "' (faces, across, scale, test, color, power, fade, flash, spoiler, ring, glow)");
                }
            }
        }
    // Rings: each lamp of one as its segments, bars along the ring square to its way.
    for (size_t k = 0; k < lamps.size();) {
        if (!lamps[k].ring) {
            ++k;
            continue;
        }
        const LampSpec c = lamps[k];
        if (!c.faces) return fail("ring: needs faces (the way the ring looks)");
        const auto [r, n] = *c.ring;
        const Vec3 f = unit({(*c.faces)[0], (*c.faces)[1], (*c.faces)[2]});
        Vec3 u = cross({0, 1, 0}, f); // across the ring, level where it can be
        u = length(u) > 1e-3f ? unit(u) : Vec3{1, 0, 0};
        const Vec3 up = cross(f, u);
        std::vector<LampSpec> seg;
        for (int j = 0; j < n; ++j) {
            const float t = 6.2831853f * float(j) / float(n);
            const Vec3 radial = u * std::cos(t) + up * std::sin(t), along = up * std::cos(t) - u * std::sin(t);
            LampSpec s = c;
            s.ring.reset();
            const Vec3 p = Vec3{c.pos[0], c.pos[1], c.pos[2]} + radial * r;
            s.pos = {p.x, p.y, p.z};
            const float wide = c.across ? length(Vec3{(*c.across)[0], (*c.across)[1], (*c.across)[2]}) : 1.0f;
            s.across = std::array<float, 3>{along.x * wide, along.y * wide, along.z * wide};
            if (c.test) s.test = std::array<float, 3>{(*c.test)[0] + p.x - c.pos[0], (*c.test)[1] + p.y - c.pos[1], (*c.test)[2] + p.z - c.pos[2]};
            seg.push_back(s);
        }
        lamps.erase(lamps.begin() + std::ptrdiff_t(k));
        lamps.insert(lamps.begin() + std::ptrdiff_t(k), seg.begin(), seg.end());
        k += seg.size();
    }
    if (lamps.size() > 32) return fail("at most 32 lamps");
    out.lists[size_t(list)] = std::move(lamps);
    return 1;
}

LampDefs resolve_lamps(const ModLamps& lamps, const LampDefs& donor, float ground, std::vector<std::string>* warnings) {
    LampDefs out = donor;
    for (size_t l = 0; l < 3; ++l) {
        // brake left out: tail's lamps (cars have their brake lamps where the tail lamps are)
        const std::optional<std::vector<LampSpec>>& given = l == 2 && !lamps.lists[2] ? lamps.lists[1] : lamps.lists[l];
        if (!given) continue;
        // The body car's lamps of this kind to take left-out fields from (a rear list: the other one when it has none).
        const std::vector<LampDef>& from = !donor[l].empty() || l == 0 ? donor[l] : donor[3 - l];
        out[l].clear();
        for (const LampSpec& s : *given) {
            const Vec3 p = point_to_car(s.pos, ground);
            // (a lamp giving its way, color and power is whole: what else it leaves out is the default, not the body car's)
            const std::optional<LampDef> t = s.faces && s.color && s.power ? std::nullopt : nearest(from, p);
            if (!t && !(s.faces && s.color && s.power)) {
                if (warnings)
                    warnings->push_back(std::string("[lamps] ") + kLampListNames[l] + ": the body car has no lamps of this kind; a lamp at " +
                                        text(s.pos) + " needs faces, color and power");
                continue;
            }
            LampDef d = t ? *t : LampDef{};
            CarLampRecord& r = d.rec;
            r.pos = p;
            if (s.faces) r.view_axis = faces_to_axis(*s.faces); // (as written: its length weighs the beam, as on many of the disc's lamps)
            if (s.across) r.xaxis = across_to_car(*s.across);
            else if (s.faces || !t) {
                // across the car, level: the up axis across the viewing axis (a lamp facing up or down: the body car's)
                const Vec3 c = cross({0, 1, 0}, r.view_axis);
                if (length(c) > 1e-3f) r.xaxis = unit(c);
                else if (!t) r.xaxis = {1, 0, 0};
            }
            if (s.test) r.test = point_to_car(*s.test, ground);
            else if (s.faces) r.test = p - r.view_axis * (t ? length(t->rec.test - t->rec.pos) : 0.0f); // as far out as the body car's
            else r.test = p + (t ? t->rec.test - t->rec.pos : Vec3{});
            const std::optional<std::array<float, 2>> sc = s.scale ? s.scale : lamps.scale[l];
            if (sc) r.a = (*sc)[0], r.b = (*sc)[1];
            else if (!t) r.a = r.b = 1;
            if (s.color) r.rgb = *s.color;
            if (s.power) r.exponent = *s.power;
            if (s.fade) r.fade = *s.fade;
            else if (!t) r.fade = true;
            if (s.flash) d.flash = s.flash->first, d.flash_phase = s.flash->second;
            if (s.spoiler) d.spoiler = *s.spoiler;
            if (s.glow) r.glow = *s.glow;
            out[l].push_back(d);
        }
    }
    return out;
}

std::string format_lamps(const LampDefs& defs, float ground) {
    std::string out = "[lamps]\n";
    for (size_t l = 0; l < 3; ++l) {
        out += std::string(kLampListNames[l]) + " =";
        for (size_t i = 0; i < defs[l].size(); ++i) {
            const LampDef& d = defs[l][i];
            const CarLampRecord& r = d.rec;
            out += i ? ", " : " ";
            out += text(point_to_gltf(r.pos, ground)) + " faces " + text(axis_to_faces(r.view_axis)) + " across " + text(across_to_gltf(r.xaxis));
            out += " scale " + text(r.a) + " " + text(r.b);
            // (a test point that is no place, as on two of Gran Turismo 3's cars: left out, the lamp's point in its place)
            const std::array<float, 3> t = point_to_gltf(r.test, ground);
            if (std::isfinite(t[0]) && std::isfinite(t[1]) && std::isfinite(t[2]) && std::fabs(t[0]) <= 20 && std::fabs(t[1]) <= 20 && std::fabs(t[2]) <= 20)
                out += " test " + text(t);
            out += " color " + text(r.rgb) + " power " + std::to_string(r.exponent) + " fade " + (r.fade ? "1" : "0");
            if (d.flash) out += " flash " + std::to_string(d.flash) + " " + text(d.flash_phase);
            if (d.spoiler) out += " spoiler 1";
            if (r.glow) out += " glow 1";
        }
        out += "\n";
    }
    return out;
}

} // namespace gt3r::race
