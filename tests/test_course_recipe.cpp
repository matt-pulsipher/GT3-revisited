// Course recipes (formats/course/course_recipe.h, docs/MODDING.md "Course recipes"): a small course of our own made
// from parts, every course on the disc from a recipe naming only it (the file itself), a disc course with another's sky
// and a wet road, and a mod with only a recipe INI loading and listing its course.

#include "test_framework.h"

#include "base/file.h"
#include "formats/course/course_file.h"
#include "formats/course/course_recipe.h"
#include "formats/course/course_weather.h"
#include "formats/course/road_glb.h"
#include "game/data/car_database.h"
#include "track/track.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <cstdio>
#include <map>
#include <set>

using namespace gt3r;
using namespace gt3r::course;

namespace {

Bytes bytes_of(std::string_view s) { return Bytes(s.begin(), s.end()); }

// A course file of tagged blocks: slot 1 "GTM1", slot 32 an Env0 block of 0x1380 bytes whose every byte is `fill`,
// and the other slots given.
Bytes small_course(const std::map<int, std::string>& slots, u8 fill) {
    std::array<Bytes, kSlotCount> s;
    s[kSlotScenery] = bytes_of("GTM1 scenery");
    s[kSlotEnv] = Bytes(0x1380, fill);
    std::memcpy(s[kSlotEnv].data(), "Env0", 4);
    for (const auto& [slot, text] : slots) s[size_t(slot)] = bytes_of(text);
    return write_course_file(s);
}

Bytes build(std::string_view ini, const std::map<std::string, Bytes>& courses, const std::map<std::string, Bytes>& files = {},
            const std::string& label = "mine") {
    RecipeSources src;
    src.course = [&](const std::string& l) -> std::optional<Bytes> {
        auto it = courses.find(l);
        return it == courses.end() ? std::nullopt : std::optional<Bytes>(it->second);
    };
    src.file = [&](const std::string& p) -> std::optional<Bytes> {
        auto it = files.find(p);
        return it == files.end() ? std::nullopt : std::optional<Bytes>(it->second);
    };
    return build_course_recipe(IniDocument::parse(ini), label, src);
}

bool throws(std::string_view ini, const std::map<std::string, Bytes>& courses, const std::map<std::string, Bytes>& files = {}) {
    try {
        build(ini, courses, files);
    } catch (const FormatError&) {
        return true;
    }
    return false;
}

} // namespace

// The parts cover each slot once; a recipe takes each part's slots from its source (absent where it has none), the
// rest from the start; `like` copies the road reflection's Env0 bytes alone.
TEST(course_recipe_small) {
    std::set<int> seen;
    for (const CoursePartRole& r : course_part_roles())
        for (int s : r.slots) {
            CHECK(s > 0 && s < int(kSlotCount));
            CHECK(seen.insert(s).second);
        }
    // Every slot the parts name (docs/MODDING.md); 8, 11, 12 and 15-20 belong to none.
    std::set<int> named = {1, 2, 3, 4, 5, 6, 7, 9, 10, 13, 14};
    for (int s = 21; s <= 40; ++s) named.insert(s);
    CHECK(seen == named && course_part_role("sky") && !course_part_role("weather"));

    const Bytes a = small_course({{21, "sky A"}, {22, "backdrop A"}, {23, "small sky A"}, {24, "low sky A"}, {30, "BLBd A"}}, 0x11);
    const Bytes b = small_course({{21, "sky B"}, {22, "backdrop B"}, {23, "small sky B"}}, 0x22);
    const std::map<std::string, Bytes> courses = {{"a", a}, {"b", b}};
    // Only the base: its file, byte for byte.
    CHECK(build("[course]\nbase = a\n", courses) == a);
    // B's sky: 21, 23 and 24 (absent in B) are B's, every other slot A's.
    const Bytes ab = build("[course]\nbase = a\n[parts]\nsky = b\n", courses);
    const std::array<Bytes, kSlotCount> sa = sections_of(a), sb = sections_of(b), sab = sections_of(ab);
    for (int s = 0; s < int(kSlotCount); ++s) CHECK(sab[size_t(s)] == (s == 21 || s == 23 || s == 24 ? sb : sa)[size_t(s)]);
    // A part from a file of the mod, a course file; the base from the mod's own course file.
    CHECK(build("[course]\nbase = a\n[parts]\nsky = parts/b\n", courses, {{"parts/b", b}}) == ab);
    CHECK(build("[parts]\nsky = b\n", courses, {{"files/courses/US/mine", a}}) == ab);
    // like: Env0 +0x10 bits 16-17, +0xC10..+0xC57 and +0xE60..+0xE7F from B, the rest A's.
    const Bytes liked = build("[course]\nbase = a\n[conditions]\nlike = b\n", courses);
    const Bytes env = sections_of(liked)[kSlotEnv];
    for (size_t i = 4; i < env.size(); ++i) {
        const bool from_b = (i >= 0x12 && i < 0x13) || (i >= 0xC10 && i < 0xC58) || (i >= 0xE60 && i < 0xE80);
        const u8 want = i == 0x12 ? u8((0x11 & ~0x03) | (0x22 & 0x03)) : from_b ? 0x22 : 0x11;
        if (env[i] != want) {
            CHECK(env[i] == want);
            break;
        }
    }
    // Refused: no base and no file, a base and a file, an unknown part or course, a missing file, a source that is
    // not a course, road values and keys [conditions] does not have, like without an Env0.
    CHECK(throws("[parts]\nsky = b\n", courses));
    CHECK(throws("[course]\nbase = a\n", courses, {{"files/courses/US/mine", a}}));
    CHECK(throws("[course]\nbase = a\n[parts]\nweather = b\n", courses));
    CHECK(throws("[course]\nbase = nowhere\n", courses));
    CHECK(throws("[course]\nbase = a\n[parts]\nsky = sky.glb\n", courses));
    CHECK(throws("[course]\nbase = a\n[parts]\nsky = parts/b\n", courses, {{"parts/b", bytes_of("not a course")}}));
    CHECK(throws("[course]\nbase = a\n[conditions]\nroad = damp\n", courses));
    CHECK(throws("[course]\nbase = a\n[conditions]\nrain = heavy\n", courses));
    CHECK(throws("[course]\nbase = a\n[conditions]\nroad = wet\n", courses)); // (no road)
    CHECK(is_course_recipe(IniDocument::parse("[conditions]\nroad = wet\n")) &&
          !is_course_recipe(IniDocument::parse("[course]\nname = Ring\nsurface = dirt\n")));
    CHECK(recipe_value_is_file("parts/sky.glb") && recipe_value_is_file("sky.glb") && !recipe_value_is_file("r_route5"));
    // [weather] is no part of the course file: a recipe makes the same file with it or without it, and it alone does
    // not make an INI a recipe.
    CHECK(build("[course]\nbase = a\n[parts]\nsky = b\n[weather]\nrain = heavy\nlightning = on\ndarkness = 0.4\n", courses) == ab);
    CHECK(!is_course_recipe(IniDocument::parse("[course]\nname = Ring\n[weather]\nrain = light\n")));
}

// A course's INI as the modding guide writes one: a comment after a value is no part of it.
TEST(course_ini_value_comments) {
    const IniDocument ini = parse_course_ini("[course]\nname = Ring #2 of three  ; as shown\nbase = trialmt   ; the course it starts from\n"
                                             "[conditions]\nroad = wet ; or dry\nlike = r_route5\t# its reflection\n"
                                             "[weather]\nrain = heavy ; off, light, heavy or 0..1\ndarkness = 0.3 ; 0..1\n[parts]\nsky = a;b\n");
    CHECK(ini.get("course", "base") == "trialmt" && ini.get("parts", "sky") == "a;b");
    const CourseConditions c = course_conditions(ini);
    CHECK(c.wet && *c.wet && c.like == "r_route5");
    CHECK(course_weather(ini) == (CourseWeather{1.0f, false, 0.3f}));
}

// Every course file on the disc from a recipe naming only it: the file, byte for byte.
TEST(course_recipe_disc_identical) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    size_t n = 0;
    for (const Volume::Entry& e : disc->volume().entries()) {
        if (e.path.rfind("courses/", 0) != 0) continue;
        const Bytes data = disc->volume().read(e);
        if (!CourseFile::looks_like_course(data)) continue;
        ++n;
        RecipeSources src;
        src.course = [&](const std::string& l) { return l == "it" ? std::optional<Bytes>(data) : std::nullopt; };
        if (build_course_recipe(IniDocument::parse("[course]\nbase = it\n"), "mine", src) != data) {
            std::printf("  %s: not identical\n", e.path.c_str());
            CHECK(false);
        }
    }
    std::printf("  %zu course files\n", n);
    CHECK(n >= 80);
}

// Trial Mountain with the wet Route 5's sky, its road wet and the road reflection settings of Route 5: the sky's slots
// are Route 5's, the road's triangles' wet flag alone changes, Env0 only in the reflection's bytes, and the course
// races: its road reads the wet surfaces.
TEST(course_recipe_disc_wet) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Vfs vfs(&disc->volume());
    const auto read = [&](const std::string& p) { return vfs.read(p); };
    const std::optional<Bytes> trial = read_course_file(read, "trialmt"), route5 = read_course_file(read, "route5");
    CHECK(trial && route5);
    if (!trial || !route5) return;
    const Bytes out = build_mod_course_recipe(
        IniDocument::parse("[course]\nbase = trialmt\n[parts]\nsky = route5\n[conditions]\nroad = wet\nlike = route5\n"),
        "wet_trial", "/nonexistent", read);
    const std::array<Bytes, kSlotCount> st = sections_of(*trial), sr = sections_of(*route5), so = sections_of(out);
    for (int s = 0; s < int(kSlotCount); ++s) {
        if (s == kSlotRoad || s == kSlotEnv) continue;
        CHECK(so[size_t(s)] == (s == 21 || s == 23 || s == 24 ? sr : st)[size_t(s)]);
    }
    // The road: the same triangles, every one wet; the bytes other than the flags as they were.
    const RoadMesh before = gtrw_road_mesh(st[kSlotRoad]), after = gtrw_road_mesh(so[kSlotRoad]);
    CHECK(before.triangles.size() == after.triangles.size() && st[kSlotRoad].size() == so[kSlotRoad].size());
    size_t changed = 0;
    for (size_t i = 0; i < std::min(before.triangles.size(), after.triangles.size()); ++i) {
        const RoadMesh::Triangle &b = before.triangles[i], &a = after.triangles[i];
        if (a.v != b.v || a.material != b.material || a.flags != u16(b.flags | 0x02)) {
            CHECK(false);
            break;
        }
        changed += a.flags != b.flags;
    }
    CHECK(changed > 0);
    RoadMesh back = after;
    for (size_t i = 0; i < back.triangles.size() && i < before.triangles.size(); ++i) back.triangles[i].flags = before.triangles[i].flags;
    CHECK(gtrw_with_road_mesh(so[kSlotRoad], back) == st[kSlotRoad]);
    // Env0: Route 5's reflection bytes, Trial Mountain's others.
    CHECK(so[kSlotEnv] == env0_with_road_reflection(st[kSlotEnv], sr[kSlotEnv]));
    CHECK(rd32(so[kSlotEnv], 0x10) == ((rd32(st[kSlotEnv], 0x10) & ~0x30000u) | (rd32(sr[kSlotEnv], 0x10) & 0x30000u)));
    CHECK(std::equal(so[kSlotEnv].begin() + 0xC10, so[kSlotEnv].begin() + 0xC58, sr[kSlotEnv].begin() + 0xC10));
    // Road dry again: Trial Mountain's road.
    CHECK(gtrw_with_wet_road(so[kSlotRoad], false) == gtrw_with_wet_road(st[kSlotRoad], false));
    // It races: the start grid's road reads wet, the tyres its wet surfaces.
    const std::unique_ptr<track::Track> t = track::Track::from_course_file(out, "wet_trial");
    const track::Pose p = t->grid_pose(0);
    const sim::SurfaceHit h = t->probe_or_ground(p.position.x, p.position.z, p.position.y + 5);
    CHECK(h.hit && (track::surface_flags(h.surface) & track::kSurfaceWet));
    const int m = track::surface_material(h.surface);
    if (m == 0 || m == 1 || m == 7 || m == 9) CHECK(track::surface_physics_index(h.surface) >= 12);
}

// A mod with only a recipe INI: the Vfs serves its course file where a mod's would be, the course table lists it
// (a wet road's category, or its base's), and a recipe that cannot be built is the mod's error.
TEST(course_recipe_mod) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const std::filesystem::path mods = test::temp_dir("course_recipe_mod") / "mods", mod = mods / "wet";
    std::filesystem::create_directories(mod / "courses");
    auto write = [&](const char* name, std::string_view text) { CHECK(write_host_file((mod / name).generic_string(), bytes_of(text))); };
    write("courses/wet_trial.ini", "[course]\nname = Wet Trial\nbase = trialmt\n[parts]\nsky = route5\n[conditions]\nroad = wet\nlike = route5\n");
    write("courses/grey_five.ini", "[course]\nname = Route 5 again\nbase = route5\n");
    write("courses/bad_mix.ini", "[course]\nname = Bad\nsurface = dirt\nbase = trialmt\n[conditions]\nroad = wet\n");
    write("courses/no_base.ini", "[course]\nname = Nothing\nbase = nowhere\n");
    write("courses/storm.ini", "[course]\nname = Storm\nbase = trialmt\n[conditions]\nroad = wet\n[weather]\nrain = heavy\nlightning = on\ndarkness = 0.3\n");
    write("courses/bad_storm.ini", "[course]\nname = Bad storm\nbase = trialmt\n[weather]\nrain = buckets\n");
    write("courses/trialmt.ini", "[course]\nname = Mine\nbase = trialmt\n[conditions]\nroad = wet\n"); // the disc's label
    write("courses/itself.ini", "[course]\nname = Itself\nbase = trialmt\n[parts]\nsky = itself\n");
    write("courses/round_a.ini", "[course]\nname = A\nbase = round_b\n");
    write("courses/round_b.ini", "[course]\nname = B\nbase = round_a\n");
    write("courses/dry_dirt.ini", "[course]\nname = Dry dirt\nbase = tahitidirt\n[conditions]\nroad = dry ; as it is\n");
    write("courses/wet_dirt.ini", "[course]\nname = Wet dirt\nbase = tahitidirt\n[conditions]\nroad = wet\n");
    write("courses/dry_five.ini", "[course]\nname = Dry five\nbase = route5\n[conditions]\nroad = dry\n");
    auto vfs = std::make_shared<Vfs>(&disc->volume());
    vfs->scan_mods(mods.generic_string(), nullptr);
    CHECK(vfs->exists("courses/US/wet_trial") && vfs->source_of("courses/US/wet_trial") == "wet");
    CHECK(!course_file_path(*vfs, "wet_trial").empty());
    const std::optional<Bytes> served = vfs->read(course_file_path(*vfs, "wet_trial"));
    CHECK(served && CourseFile::looks_like_course(*served));
    const auto read = [vfs](const std::string& p) { return vfs->read(p); };
    data::CarDatabase db;
    CHECK(db.load(read));
    CHECK(db.mod_course("wet_trial") && db.mod_course("grey_five") && !db.mod_course("bad_mix") && !db.mod_course("no_base"));
    CHECK(db.mod_car_errors().size() == 8);
    int itself = 0;
    for (const std::string& e : db.mod_car_errors())
        if (e.find("itself.ini") != std::string::npos) {
            ++itself;
            CHECK(e.find("loop") != std::string::npos);
        }
    CHECK(itself > 0);
    CHECK(!db.mod_course("itself") && !db.mod_course("round_a") && !db.mod_course("round_b") && !db.mod_course("wet_dirt"));
    // The disc's own course is still the disc's under a recipe of its label.
    {
        const std::string path = course_file_path(*vfs, "trialmt");
        const Volume::Entry* e = disc->volume().find(path);
        CHECK(e && vfs->read(path) == disc->volume().read(*e));
    }
    // [weather]: kept beside the course, not in its file (the storm's file is the wet Trial Mountain's alone).
    CHECK(db.mod_course("storm") && !db.mod_course("bad_storm"));
    CHECK(db.course_weather("storm") == (CourseWeather{1.0f, true, 0.3f}));
    CHECK(!db.course_weather("wet_trial").any() && !db.course_weather("trialmt").any());
    const std::optional<Bytes> storm = vfs->read(course_file_path(*vfs, "storm"));
    const Bytes wet_alone = build_mod_course_recipe(IniDocument::parse("[course]\nbase = trialmt\n[conditions]\nroad = wet\n"),
                                                    "storm", mod.generic_string(), read);
    CHECK(storm && *storm == wet_alone);
    auto category = [&](const std::string& l) {
        for (const data::Course& c : db.courses())
            if (c.label == l) return int(c.surface);
        return -1;
    };
    CHECK(category("wet_trial") == 1 && category("grey_five") == category("route5") && category("route5") == 1);
    CHECK(category("trialmt") == 0);
    CHECK(category("tahitidirt") == 2 && category("dry_dirt") == 2 && category("dry_five") == 0);
}

// A game that keeps its courses elsewhere, in more than one file: the recipe served at each of its paths, built by
// its own builder; a path outside the mod's folder is refused.
TEST(course_recipe_served_paths) {
    const std::filesystem::path mods = test::temp_dir("course_recipe_served_paths") / "mods", mod = mods / "own";
    std::filesystem::create_directories(mod / "courses");
    CHECK(write_host_file((mod / "courses/my_ring.ini").generic_string(), bytes_of("[course]\nbase = somewhere\n")));
    CHECK(write_host_file((mod / "courses/plain.ini").generic_string(), bytes_of("[course]\nname = Plain\n")));
    CHECK(write_host_file((mod / "part.bin").generic_string(), bytes_of("part")));
    Vfs vfs(nullptr);
    Vfs::CourseRecipes r;
    r.paths = [](const std::string& label) { return std::vector<std::string>{"crs/" + label, "crs/" + label + ".ad"}; };
    r.build = [](const IniDocument& ini, const std::string& label, const std::string& path, const std::string& root,
                 const Vfs::CourseRecipes::Reader&) {
        const std::optional<Bytes> part = read_mod_folder_file(root, "part.bin");
        return bytes_of(path + "|" + label + "|" + ini.get("course", "base").value_or("") + "|" +
                        std::string(part ? std::string(part->begin(), part->end()) : ""));
    };
    vfs.set_course_recipes(r);
    vfs.scan_mods(mods.generic_string(), nullptr);
    CHECK(vfs.exists("crs/my_ring") && vfs.exists("crs/my_ring.ad") && !vfs.exists("courses/US/my_ring"));
    CHECK(!vfs.exists("crs/plain")); // (not a recipe)
    const std::optional<Bytes> course = vfs.read("crs/my_ring"), ad = vfs.read("crs/my_ring.ad");
    CHECK(course && std::string(course->begin(), course->end()) == "crs/my_ring|my_ring|somewhere|part");
    CHECK(ad && std::string(ad->begin(), ad->end()) == "crs/my_ring.ad|my_ring|somewhere|part");
    CHECK(vfs.source_of("crs/my_ring.ad") == "own");
    for (const char* bad : {"../x", "a/../../x", "a/..", "c:/x", ".."}) {
        bool threw = false;
        try {
            read_mod_folder_file(mod.generic_string(), bad);
        } catch (const FormatError&) {
            threw = true;
        }
        CHECK(threw);
    }
}
