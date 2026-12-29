// A mod car's [lamps] section (race/car_lamp_list.h): reading it, filling in the fields a lamp leaves
// out from the body car's lamps, and the text format_lamps writes reading back to the same lamps.

#include "test_framework.h"

#include "disc/volume.h"
#include "formats/model/car_model.h"
#include "race/car_lamp_list.h"

#include <cmath>
#include <string>

using namespace gt3r;
using namespace gt3r::race;

namespace {

bool near(float a, float b, float tol = 1e-5f) { return std::fabs(a - b) <= tol; }
bool near(const render::Vec3& a, const render::Vec3& b, float tol = 1e-5f) { return near(a.x, b.x, tol) && near(a.y, b.y, tol) && near(a.z, b.z, tol); }

// A body car's lamp, in the car's frame (the nose towards -Z).
LampDef lamp(render::Vec3 pos, render::Vec3 view, std::array<float, 3> rgb, int power) {
    LampDef d;
    d.rec.pos = pos, d.rec.view_axis = view, d.rec.xaxis = {view.z > 0 ? 1.0f : -1.0f, 0, 0};
    d.rec.test = pos - view * 0.2f;
    d.rec.a = d.rec.b = 1;
    d.rec.rgb = rgb, d.rec.exponent = power, d.rec.fade = true;
    return d;
}

// format_lamps' text read back key by key; a key that does not read prints `label` and the error.
ModLamps read_lamps(const std::string& text, const std::string& label) {
    ModLamps m;
    size_t at = text.find('\n') + 1; // (past "[lamps]")
    while (at < text.size()) {
        const size_t end = text.find('\n', at), eq = text.find('=', at);
        CHECK(eq < end && end != std::string::npos);
        if (eq >= end || end == std::string::npos) break;
        std::string err;
        const bool read = parse_lamps_key(m, text.substr(at, eq - 1 - at), text.substr(eq + 1, end - eq - 1), &err) == 1;
        if (!read) std::printf("  %s: %s\n", label.c_str(), err.c_str());
        CHECK(read);
        at = end + 1;
    }
    return m;
}

LampDefs donor() {
    LampDefs d;
    // headlamps toed out (the viewing axis's x away from the middle), and a blue marker further out
    LampDef h = lamp({0.5f, 0.5f, -2.0f}, {0.05f, 0, 0.9987f}, {1, 0.83f, 0.5f}, 16);
    h.rec.xaxis = {0.9987f, 0, -0.05f};
    d[0].push_back(h);
    d[0].push_back(lamp({0.8f, 0.5f, -1.9f}, {0, 0, 1}, {0.5f, 0.67f, 1}, 8));
    d[1].push_back(lamp({0.6f, 0.7f, 2.0f}, {0, 0, -1}, {1, 0, 0}, 4));
    d[2].push_back(lamp({0.6f, 0.7f, 2.0f}, {0, 0, -1}, {1, 0, 0}, 4));
    d[2].back().rec.fade = false;
    return d;
}

} // namespace

TEST(car_lamp_list_parse) {
    ModLamps m;
    std::string e;
    CHECK(parse_lamps_key(m, "head", "0.62 0.62 2.07, -0.62 0.62 2.07", &e) == 1);
    CHECK(m.lists[0] && m.lists[0]->size() == 2 && near((*m.lists[0])[1].pos[0], -0.62f));
    // a list of bare numbers is a lamp each three
    CHECK(parse_lamps_key(m, "tail", "0.6 0.8 -2 -0.6 0.8 -2", &e) == 1 && m.lists[1]->size() == 2);
    CHECK(parse_lamps_key(m, "brake", "0 1.1 -1.9 scale 1.6 0.3 color 1 0 0 power 4 fade 0, 0.6 0.8 -2 scale 1.2", &e) == 1);
    const LampSpec& c = (*m.lists[2])[0];
    CHECK(c.scale && near((*c.scale)[0], 1.6f) && near((*c.scale)[1], 0.3f) && c.color && c.power == 4 && c.fade == false);
    CHECK((*m.lists[2])[1].scale && near((*(*m.lists[2])[1].scale)[1], 1.2f)); // one number: a round lamp
    CHECK(parse_lamps_key(m, "head_scale", "1.3", &e) == 1 && m.scale[0] && near((*m.scale[0])[1], 1.3f));
    CHECK(parse_lamps_key(m, "head", "0 1 2 flash 2 0.25 spoiler 1", &e) == 1 && (*m.lists[0])[0].flash->first == 2 && *(*m.lists[0])[0].spoiler);
    // written empty: no lamps
    CHECK(parse_lamps_key(m, "tail", "", &e) == 1 && m.lists[1] && m.lists[1]->empty());
    CHECK(parse_lamps_key(m, "fog", "0 0 0", &e) == 0);
    CHECK(parse_lamps_key(m, "head", "0 1", &e) == -1);
    CHECK(parse_lamps_key(m, "head", "0 1 2 glow 3", &e) == -1 && e.find("glow") != std::string::npos);
    CHECK(parse_lamps_key(m, "head", "scale 1 0 1 2", &e) == -1);
    CHECK(parse_lamps_key(m, "head", "0 1 50", &e) == -1);
    CHECK(parse_lamps_key(m, "head", "0 1 2,, 0 1 2", &e) == -1);
    CHECK(parse_lamps_key(m, "head", "0 1 2 power 2.5", &e) == -1);
    CHECK(parse_lamps_key(m, "brake_scale", "0", &e) == -1);
}

TEST(car_lamp_list_ring) {
    ModLamps m;
    std::string e;
    // a ring of 8 facing forward (+Z), 0.1 m in radius, about a headlamp at (0.6, 0.6, 2); a second lamp after it
    CHECK(parse_lamps_key(m, "head", "0.6 0.6 2 faces 0 0 1 ring 0.1 8 scale 0.4 0.1 test 0.6 0.6 2.05 color 1 1 1 power 8, -0.6 0.6 2", &e) == 1);
    CHECK(m.lists[0]->size() == 9);
    float far = 0;
    for (size_t j = 0; j < 8; ++j) {
        const LampSpec& s = (*m.lists[0])[j];
        const render::Vec3 r{s.pos[0] - 0.6f, s.pos[1] - 0.6f, s.pos[2] - 2};
        CHECK(near(render::length(r), 0.1f) && near(r.z, 0)); // on the ring, square to its way
        const render::Vec3 a{(*s.across)[0], (*s.across)[1], (*s.across)[2]};
        CHECK(near(render::dot(a, r), 0) && near(render::length(a), 1)); // each bar along the ring
        CHECK(s.test && near((*s.test)[2] - s.pos[2], 0.05f) && near((*s.test)[0], s.pos[0]));
        CHECK(!s.ring && s.scale && near((*s.scale)[1], 0.1f) && s.power == 8);
        far = std::max(far, s.pos[1]);
    }
    CHECK(near(far, 0.7f)); // its top at the radius
    CHECK(near((*m.lists[0])[8].pos[0], -0.6f));
    // 12 segments if not given; the segments count against the 32
    CHECK(parse_lamps_key(m, "tail", "0 1 -2 faces 0 0 -1 ring 0.05", &e) == 1 && m.lists[1]->size() == 12);
    CHECK(parse_lamps_key(m, "tail", "0 1 -2 faces 0 0 -1 ring 0.05 20, 1 1 -2 faces 0 0 -1 ring 0.05 20", &e) == -1);
    CHECK(parse_lamps_key(m, "tail", "0 1 -2 ring 0.05", &e) == -1 && e.find("faces") != std::string::npos);
    CHECK(parse_lamps_key(m, "tail", "0 1 -2 faces 0 0 -1 ring 0.05 2", &e) == -1);
    CHECK(parse_lamps_key(m, "tail", "0 1 -2 faces 0 0 -1 ring 0", &e) == -1);
    // glow: a tail lamp drawn with the glow; read, kept by resolve_lamps
    CHECK(parse_lamps_key(m, "tail", "0.9 0.6 1.5 faces 1 0 0 color 1 0.5 0 power 2 glow 1", &e) == 1 && *(*m.lists[1])[0].glow);
    const LampDefs r = resolve_lamps(m, donor(), 0);
    CHECK(r[1].size() == 1 && r[1][0].rec.glow && r[0].size() == 9 && !r[0][0].rec.glow);
}

TEST(car_lamp_list_resolve) {
    const LampDefs d = donor();
    ModLamps m;
    std::string e;
    // glTF frame: the car facing +Z; the body 0.1 m below the car's frame
    CHECK(parse_lamps_key(m, "head", "-0.55 0.6 2.1, 0.55 0.6 2.1, -0.85 0.6 2.0", &e) == 1);
    CHECK(parse_lamps_key(m, "tail", "0.7 0.8 -2.1 scale 1.5", &e) == 1);
    std::vector<std::string> w;
    const LampDefs r = resolve_lamps(m, d, 0.1f, &w);
    CHECK(w.empty());
    CHECK(r[0].size() == 3 && r[1].size() == 1);
    // turned half a turn and moved down: glTF (-0.55, 0.6, 2.1) is the car's (0.55, 0.5, -2.1), the donor headlamp's side
    CHECK(near(r[0][0].rec.pos, {0.55f, 0.5f, -2.1f}));
    CHECK(near(r[0][0].rec.view_axis, {0.05f, 0, 0.9987f}) && r[0][0].rec.exponent == 16);
    CHECK(near(r[0][0].rec.test, r[0][0].rec.pos - render::Vec3{0.05f, 0, 0.9987f} * 0.2f));
    // the other side: the headlamp mirrored, toed out the other way
    CHECK(near(r[0][1].rec.pos, {-0.55f, 0.5f, -2.1f}) && near(r[0][1].rec.view_axis, {-0.05f, 0, 0.9987f}));
    CHECK(near(r[0][1].rec.xaxis, {0.9987f, 0, 0.05f}));
    // nearest the marker: its color and power
    CHECK(near(r[0][2].rec.rgb[2], 1.0f) && r[0][2].rec.exponent == 8);
    CHECK(near(r[1][0].rec.a, 1.5f) && near(r[1][0].rec.b, 1.5f));
    // brake left out: tail's lamps as written (its scale too), the rest from the body car's brake lamps
    CHECK(r[2].size() == 1 && near(r[2][0].rec.pos, {-0.7f, 0.7f, 2.1f}) && !r[2][0].rec.fade && near(r[2][0].rec.a, 1.5f));
    // a whole lamp needs no body car; a lamp that is not whole does
    ModLamps n;
    CHECK(parse_lamps_key(n, "head", "0 0.6 2 faces 0 0 1 color 1 1 1 power 16, 0.5 0.6 2", &e) == 1);
    const LampDefs none = resolve_lamps(n, LampDefs{}, 0, &w);
    CHECK(none[0].size() == 1 && w.size() == 1);
    CHECK(near(none[0][0].rec.view_axis, {0, 0, 1}) && near(none[0][0].rec.xaxis, {1, 0, 0}) && near(none[0][0].rec.a, 1.0f) && none[0][0].rec.fade);
    // a list not written keeps the body car's
    CHECK(none[1].empty() && resolve_lamps(n, d, 0)[1].size() == 1);
}

TEST(car_lamp_list_round_trip) {
    LampDefs d = donor();
    d[0][1].flash = 2, d[0][1].flash_phase = 0.35f;
    d[0][0].spoiler = true;
    d[2][0].rec.a = 2.7f, d[2][0].rec.b = 0.25f;
    d[1][0].rec.glow = true;
    for (float ground : {0.0f, 0.13f}) {
        const std::string text = format_lamps(d, ground);
        const ModLamps m = read_lamps(text, "round trip");
        // read back against a body car with other lamps: the same lamps
        const LampDefs r = resolve_lamps(m, donor(), ground);
        for (size_t l = 0; l < 3; ++l) {
            CHECK(r[l].size() == d[l].size());
            for (size_t i = 0; i < r[l].size() && i < d[l].size(); ++i) {
                const CarLampRecord &a = r[l][i].rec, &b = d[l][i].rec;
                const float tol = ground == 0 ? 0.0f : 1e-6f; // (the drop added and taken away again)
                CHECK(near(a.pos, b.pos, tol) && near(a.test, b.test, tol) && near(a.view_axis, b.view_axis, 0) && near(a.xaxis, b.xaxis, 0));
                CHECK(a.a == b.a && a.b == b.b && a.rgb == b.rgb && a.exponent == b.exponent && a.fade == b.fade && a.glow == b.glow);
                CHECK(r[l][i].flash == d[l][i].flash && r[l][i].flash_phase == d[l][i].flash_phase && r[l][i].spoiler == d[l][i].spoiler);
            }
        }
    }
}

TEST(car_lamp_list_disc_round_trip) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    size_t cars = 0, lamps = 0, odd_tests = 0;
    for (const std::string& name : disc->volume().list_dir("cars/day/")) {
        if (name.empty() || name.back() == '/') continue;
        const Volume::Entry* e = disc->volume().find("cars/day/" + name);
        if (!e) continue;
        const Bytes file = disc->volume().read(*e);
        if (!CarFile::is_car(file)) continue;
        const LampDefs d = lamp_defs(CarLampSet::parse(CarFile::parse(file).info));
        const std::string text = format_lamps(d, 0.12f);
        const ModLamps m = read_lamps(text, "cars/day/" + name);
        const LampDefs r = resolve_lamps(m, {}, 0.12f);
        ++cars;
        for (size_t l = 0; l < 3; ++l) {
            CHECK(r[l].size() == d[l].size());
            for (size_t i = 0; i < r[l].size() && i < d[l].size(); ++i, ++lamps) {
                const CarLampRecord &a = r[l][i].rec, &b = d[l][i].rec;
                // (a test point that is no place, as on ho0097 and ma0097: written out as the lamp's point)
                const bool odd = !(std::fabs(b.test.x) <= 20 && std::fabs(b.test.y) <= 20 && std::fabs(b.test.z) <= 20);
                odd_tests += odd;
                const bool ok = near(a.pos, b.pos, 1e-6f) && (odd ? near(a.test, a.pos, 0) : near(a.test, b.test, 1e-6f)) && near(a.view_axis, b.view_axis, 0) && near(a.xaxis, b.xaxis, 0) &&
                                a.a == b.a && a.b == b.b && a.rgb == b.rgb && a.exponent == b.exponent && a.fade == b.fade;
                if (!ok) std::printf("  cars/day/%s: list %zu lamp %zu read back differently\n", name.c_str(), l, i);
                CHECK(ok);
            }
        }
    }
    std::printf("  %zu cars, %zu lamps (%zu with a test point that is no place)\n", cars, lamps, odd_tests);
    CHECK(cars > 100 && lamps > 0);
}
