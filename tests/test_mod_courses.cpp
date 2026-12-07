// Courses of a mod's own (docs/MODDING.md "Adding courses"): the course table's record, and the art the menus show.

#include "base/file.h"
#include "formats/png_writer.h"
#include "game/data/car_database.h"
#include "game/gt_mode_mods.h"
#include "menu/flow/menu_set.h"
#include "test_framework.h"
#include "vfs/mod_archive.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <filesystem>

using namespace gt3r;
using namespace gt3r::test;

namespace {

Bytes bytes_of(std::string_view s) { return Bytes(s.begin(), s.end()); }

const menu::Element* hidden(const menu::Page& p, const std::string& name) {
    for (const menu::Layer& l : p.layers)
        if (l.name == "hidden")
            for (const menu::Element& e : l.elements)
                if (e.name == name) return &e;
    return nullptr;
}

} // namespace

// A folder with only courses/ (no mod.ini) is a mod; the Vfs lists its definitions.
TEST(mod_course_listed) {
    const std::filesystem::path dir = temp_dir("mod_course_listed"), mods = dir / "mods", zip = dir / "bare.zip";
    std::string err;
    CHECK(write_host_file(zip.generic_string(), write_zip({{"courses/ring.ini", bytes_of("[course]\nname = Ring\n")}})));
    const std::unique_ptr<ZipArchive> z = ZipArchive::open(zip.generic_string(), &err);
    CHECK(z && plan_mod_install(*z, "bare.zip", mods.generic_string(), &err).has_value());
    std::filesystem::create_directories(mods / "ring" / "courses");
    CHECK(write_host_file((mods / "ring" / "courses" / "ring.ini").generic_string(), bytes_of("[course]\nname = Ring\n")));
    Vfs vfs(nullptr);
    vfs.scan_mods(mods.generic_string(), nullptr);
    const std::optional<Bytes> list = vfs.read(Vfs::kModCarsList);
    CHECK(list && std::string(list->begin(), list->end()).find("/courses/ring.ini") != std::string::npos);
}

TEST(mod_course_disc) {
    Disc* disc = test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    auto vfs = std::make_shared<Vfs>(&disc->volume());
    const std::filesystem::path mod = temp_dir("mod_course_disc") / "ring";
    std::filesystem::create_directories(mod / "courses");
    auto write = [&](const char* name, const Bytes& b) { CHECK(write_host_file((mod / name).generic_string(), b)); };
    write("courses/test_ring.ini",
          bytes_of("[course]\nname = Test Ring\nsurface = dirt\nicon = icon.png\nlogo = logo.png\nmap = map.png\npicture = still.png\n"));
    write("courses/trialmt.ini", bytes_of("[course]\nname = Not this one\n"));
    write("courses/bad_ring.ini", bytes_of("[course]\nsurface = water\n"));
    write("courses/no_file.ini", bytes_of("[course]\nname = No file\n"));
    write("courses/junk_ring.ini", bytes_of("[course]\nname = Junk\n"));
    write("courses/L_ring.ini", bytes_of("[course]\nname = License\n"));
    write("icon.png", encode_png(110, 84, std::vector<u32>(110 * 84, 0xFF0000FFu)));
    write("logo.png", encode_png(30, 10, std::vector<u32>(30 * 10, 0xFF0000FFu)));
    write("map.png", encode_png(20, 20, std::vector<u32>(20 * 20, 0xFF0000FFu)));
    std::string list;
    for (const char* f : {"test_ring", "trialmt", "bad_ring", "no_file", "junk_ring", "L_ring"})
        list += "ring\t" + (mod / "courses" / f).generic_string() + ".ini\n";
    // The mod's course files: Trial Mountain's as test_ring's, and one that is not a course file.
    const std::optional<Bytes> trial = vfs->read(course_file_path(*vfs, "trialmt"));
    CHECK(trial.has_value());
    const menu::flow::FileReader read = [vfs, list, trial](const std::string& p) -> std::optional<Bytes> {
        if (p == Vfs::kModCarsList) return bytes_of(list);
        if (p == "courses/US/test_ring" || p == "courses/US/L_ring") return trial;
        if (p == "courses/US/junk_ring") return bytes_of("not a course file");
        return vfs->read(p);
    };
    data::CarDatabase db;
    for (int k = 0; k < 2; ++k) { // (loaded again: listed once)
        CHECK(db.load(read));
        CHECK(db.mod_courses().size() == 1 && db.mod_course("test_ring") && !db.mod_course("trialmt"));
        // A label the disc has, an unknown surface, no course file, a file that is not a course, a license label.
        CHECK(db.mod_car_errors().size() == 5);
    }
    const auto c = std::find_if(db.courses().begin(), db.courses().end(), [](const data::Course& x) { return x.label == "test_ring"; });
    CHECK(c != db.courses().end() && c->name == "Test Ring" && c->surface == 2);
    // The rest of the record is the disc's first course's.
    const auto& courses = db.table(data::TableId::Course);
    const ByteSpan* ring = db.record(data::TableId::Course, std::string("test_ring"));
    CHECK(ring && ring->size() == courses.records[0].size());
    if (ring && ring->size() > 14) CHECK(std::equal(ring->begin() + 14, ring->end(), courses.records[0].begin() + 14));
    if (!db.mod_courses().empty()) CHECK(db.mod_courses()[0].picture == (mod / "still.png").generic_string());

    game::install_mod_menu_patches();
    game::forget_mod_menu_plan();
    // GT Mode's race pages: the tile and the name.
    menu::flow::MenuSet gt(read, "gt_mode", "US");
    if (const menu::flow::MenuSet::PageRef p = gt.page("r/beginner/gsunday_e")) {
        const menu::Element *tile = hidden(p.layout(), "test_ring"), *name = hidden(p.layout(), "test_ring_doc");
        CHECK(tile && tile->image && tile->image->image < p.scene->images().size() && p.scene->images()[tile->image->image].width == 110);
        CHECK(name && name->text && name->text->text == "Test Ring");
    }
    // The arcade course page keeps the pickers' art, without the text that would list the course in its strip.
    menu::flow::MenuSet arcade(read, "arcade", "US");
    if (const menu::flow::MenuSet::PageRef p = arcade.page("ar/select_course")) {
        CHECK(hidden(p.layout(), "test_ring") && hidden(p.layout(), "test_ring_mini") && hidden(p.layout(), "test_ring_logo"));
        CHECK(!hidden(p.layout(), "test_ring_doc"));
    }
    game::forget_mod_menu_plan();
}
