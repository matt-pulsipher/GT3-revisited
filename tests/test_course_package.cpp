// The on-the-wire recipe is self-contained apart from disc labels. A downloaded course
// mounts like any other mod, and a player who already has it computes the same offer.
#include "test_framework.h"

#include "base/file.h"
#include "base/sha256.h"
#include "formats/course/course_glb.h"
#include "formats/png_writer.h"
#include "game/course_package.h"
#include "game/data/car_database.h"
#include "vfs/vfs.h"

#include <filesystem>

using namespace gt3r;
namespace fs = std::filesystem;

namespace {

void write(const fs::path& path, const Bytes& b) {
    fs::create_directories(path.parent_path());
    CHECK(write_host_file(path.generic_string(), b));
}

void definition(const fs::path& dir, const std::string& label, const std::string& text) {
    write(dir / "courses" / (label + ".ini"), Bytes(text.begin(), text.end()));
}

template<class F>
bool refused(F f) {
    try {
        f();
    } catch (const FormatError&) {
        return true;
    }
    return false;
}

} // namespace

TEST(course_package_validation) {
    const fs::path root = test::temp_dir("course_package_validation");
    Vfs vfs(nullptr);
    const auto& format = game::gt3_course_format();
    // User packages cannot add arbitrary paths, require a second mod, or stand in for disc files.
    for (const auto& label : {"", "../here", "a/b", "a.b", "C:\\here", "L_test"})
        CHECK(!game::valid_course_label(label));
    for (const auto& ini : {"[course]\nbase = ../private.crs\n", "[course]\nbase = missing\n", "[course]\nbase = ring\n",
                            "[course]\nbase = a\nbase = b\n", "[course]\nbase = file.crs\n[mod]\npriority = 200\n",
                            "[course]\nbase = file.crs\n", "[course]\nbase = file.crs\n[weather]\nrain = buckets\n"}) {
        definition(root / "mine", "ring", ini);
        write(root / "mine/file.crs", Bytes(100, 0));
        vfs.scan_mods(root.generic_string(), nullptr);
        CHECK(refused([&] { game::build_course_package(vfs, format, "ring"); }));
    }
    CHECK(refused([&] { game::read_course_package(Bytes(128, 0), vfs, format, "ring"); }));
}

TEST(course_package_manual_pictures) {
    const fs::path root = test::temp_dir("course_package_manual_pictures");
    Vfs host(nullptr), guest(nullptr);
    auto format = game::gt3_course_format();
    // Keep this a no-disc test. Only the native track parser and road digest are stand-ins.
    format.prepare = [](game::CourseInput&, const std::string&, const Vfs&, const std::string&) {};
    format.check = [](const Vfs&, const std::string&, const IniDocument&, const game::CourseFileReader&) {
        return std::string("road");
    };
    std::vector<u32> pixels(160 * 120);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xff000000u | (u32(i) * 99431u);
    const auto manual = [&](Vfs& vfs, const fs::path& dir, const Bytes& png) {
        definition(dir, "ring", "[course]\nbase = track.crs\npicture = art.png\n");
        write(dir / "track.crs", Bytes{1, 2, 3});
        write(dir / "art.png", png);
        vfs.scan_mods(dir.parent_path().generic_string(), nullptr);
        return game::build_course_package(vfs, format, "ring");
    };
    const auto pkg = manual(host, root / "host/Ring", encode_png(160, 120, pixels));
    const auto copy = manual(guest, root / "guest/My copy", encode_png_rgb(160, 120, pixels));
    CHECK(pkg.offer == copy.offer && pkg.blob == copy.blob);
    const auto unpacked = game::read_course_package(pkg.blob, guest, format, "ring");
    CHECK(unpacked.files.at(1).path == "inputs/picture.png");
    // GTCRS1 with the original zlib 1.3.1 encoder, including PNG framing and filter bytes.
    CHECK(sha256_hex(unpacked.files.at(1).data) == "128e6fefe022cd975ef87300d64fdb5dd15cd1cdc23769f8448f4fcebb264814");

    // A local file over the limit fails before being read or sent. Show which input to check.
    fs::resize_file(root / "host/Ring/track.crs", net::kMaxPackage + 1);
    net::Session session;
    net::Settings settings;
    settings.course = "ring";
    const game::CourseLibrary library{host, format, {}, [](const std::string&) { return game::CourseLibrary::Kind::Mod; }, {}};
    const auto reason = game::offer_course(session, settings, library);
    CHECK(reason.find("track.crs") != std::string::npos && reason.find("128 MiB") != std::string::npos);
    CHECK(!settings.course_mod);
}

TEST(course_package_disc) {
    auto* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const fs::path root = test::temp_dir("course_package_disc"), mod = root / "host/mine", mods = root / "guest";
    const auto& format = game::gt3_course_format();
    Vfs host(&disc->volume()), guest(&disc->volume());
    definition(mod, "wet_trial", "[course]\nname = Wet Trial\nbase = trialmt ; local only\nicon = my.png\n"
                                 "[parts]\nsky = route5\n[conditions]\nroad = wet\nlike = route5\n[weather]\nrain = light\n");
    write(mod / "my.png", encode_png(2, 2, std::vector<u32>(4, 0xFFAA3344u)));
    write(mod / "files/unrelated", Bytes(65536, 1));
    definition(mod, "other", "[course]\nbase = wet_trial\n");
    definition(mod, "menu_trial", "[course]\nbase = trialmt\nshort_name = Trial\n");
    host.scan_mods((root / "host").generic_string(), nullptr);
    const auto pkg = game::build_course_package(host, format, "wet_trial");
    CHECK(pkg.offer.hash == sha256_hex(pkg.blob) && pkg.offer.size == pkg.blob.size());
    CHECK(pkg.offer.name == "Wet Trial" && pkg.blob.size() < 1024); // no disc file or unrelated files sent
    // The GT4 menu extension is opt-in. A GT3 course still uses the original schema.
    CHECK(refused([&] { game::build_course_package(host, format, "menu_trial"); }));
    CHECK(refused([&] { game::build_course_package(host, format, "other"); }));
    CHECK(refused([&] { game::read_course_package(pkg.blob, guest, format, "another"); }));
    CHECK(refused([&] { game::read_course_package(pkg.blob, guest, format, "wet_trial", "Another course"); }));
    CHECK(refused([&] { game::read_course_package(pkg.blob, Vfs(nullptr), format, "wet_trial"); }));
    Bytes bad = pkg.blob;
    bad.push_back(0);
    CHECK(refused([&] { game::read_course_package(bad, guest, format, "wet_trial"); }));
    bad.resize(bad.size() - 2);
    CHECK(refused([&] { game::read_course_package(bad, guest, format, "wet_trial"); }));
    // A valid package with the wrong road digest is refused even if its transport hash is correct.
    net::Reader reader(pkg.blob);
    reader.str(), reader.str();
    bad = pkg.blob;
    reader.str();
    bad[bad.size() - reader.remaining() - 1] ^= 1;
    CHECK(refused([&] { game::read_course_package(bad, guest, format, "wet_trial"); }));

    const auto unpacked = game::read_course_package(pkg.blob, guest, format, "wet_trial");
    CHECK(unpacked.files.size() == 2 && unpacked.files.front().path == "inputs/icon.png");
    CHECK(unpacked.files.back().path == "courses/wet_trial.ini");
    const auto dir = game::install_mod_package(unpacked, pkg.offer.hash, mods.generic_string(), pkg.offer.name, "Player");
    CHECK(dir && !host_path_exists(*dir + "/files"));
    guest.scan_mods(mods.generic_string(), nullptr);
    CHECK(game::build_course_package(guest, format, "wet_trial").blob == pkg.blob);
    CHECK(guest.read(course_file_path(guest, "wet_trial")) == host.read(course_file_path(host, "wet_trial")));
    data::CarDatabase db;
    CHECK(db.load([&](const std::string& p) { return guest.read(p); }));
    CHECK(db.mod_course("wet_trial") && !db.mod_course("other"));
}

TEST(course_package_native) {
    auto* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const fs::path root = test::temp_dir("course_package_native"), mod = root / "host/mine", mods = root / "guest";
    Vfs host(&disc->volume()), guest(&disc->volume());
    const auto& format = game::gt3_course_format();
    // Stand-alone native input and a part: exercise each using the test disc locally.
    const auto file = host.read(course_file_path(host, "trialmt"));
    if (!file) SKIP("needs Trial Mountain");
    write(mod / "files/courses/US/ring", *file);
    definition(mod, "ring", "[course]\nname = Ring\n");
    definition(mod, "bits", "[course]\nbase = route5\n[parts]\nsky = files/courses/US/ring\n");
    write(mod / "art/Trial Mountain.glb", course::export_course_glb(*file, "trialmt"));
    definition(mod, "layout", "[course]\nbase = trialmt\n[parts]\nroad = art/Trial Mountain.glb\n");
    host.scan_mods((root / "host").generic_string(), nullptr);
    for (const std::string label : {"ring", "bits", "layout"}) {
        const auto pkg = game::build_course_package(host, format, label);
        const auto p = game::read_course_package(pkg.blob, guest, format, label);
        const std::string key = label == "ring" ? "base" : label == "layout" ? "road" : "sky";
        CHECK(p.files.size() == 2 && p.files.front().path == "inputs/" + key + ".crs");
        if (label != "ring") CHECK(pkg.blob.size() < file->size());
        CHECK(game::install_mod_package(p, pkg.offer.hash, mods.generic_string(), pkg.offer.name, "Player"));
        guest.scan_mods(mods.generic_string(), nullptr);
        CHECK(game::build_course_package(guest, format, label).blob == pkg.blob);
    }
}
