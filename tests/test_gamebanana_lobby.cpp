#include "test_framework.h"
#include "base/app_identity.h"
#include "base/sha256.h"
#include "disc/disc.h"
#include "formats/png_writer.h"
#include "game/course_package.h"
#include "game/data/car_database.h"
#include "game/gamebanana_package.h"
#include "game/livery_package.h"
#include "game/net_car.h"
#include "game/wheel_package.h"
#include "race/custom_paints.h"
#include "race/livery_template.h"
#include "vfs/gamebanana_install.h"

#include <filesystem>

using namespace gt3r;

TEST(gamebanana_lobby_disc) {
    auto* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    auto& volume = disc->volume();
    const auto owner = test::temp_dir("gamebanana_lobby").generic_string() + "/", guest = owner + "guest/";
    std::filesystem::create_directory(guest);
    const auto bytes = [](std::string_view s) { return Bytes(s.begin(), s.end()); };
    const auto paint = race::make_livery_template(volume.read(*volume.find("cars/day/ni0137")), "ni0137", 0, 2);
    CHECK(paint && !paint->canvases.empty());
    if (!paint || paint->canvases.empty()) return;
    auto image = paint->canvases.front();
    for (auto& pixel : image.rgba) pixel = 0xFFFF00FF;
    const auto zip = write_zip({
        {"cars_pack/mod.ini", bytes("[mod]\nname = Cars\n")},
        {"cars_pack/cars/gb_test.ini", bytes("[car]\nlabel = gb_test\nname = Test\nmaker = Testco\ndonor = r34_gtr_v_99\n")},
        {"extras/mod.ini", bytes("[mod]\nname = Extras\n")},
        {"extras/courses/wet_trial.ini", bytes("[course]\nname = Wet Trial\nbase = trialmt\n")},
        {"extras/wheels/gb_rim.ini", bytes("[wheel]\nbrand = BBS\nmodel = disc:enw001_s\nfor_sale = no\n")},
        {"extras/liveries/stripe/livery.ini", bytes("[livery]\nname = Stripe\nmodel = ni0137\nfinish = 0\n")},
        {"extras/liveries/stripe/" + image.file, encode_png(image.width, image.height, image.rgba)},
        {"extras/files/unrelated", bytes("never install this")}});
    const auto profile = bytes(R"({"_idRow":42,"_sName":"Race pack","_sInitialVisibility":"show","_aGame":{"_idRow":26834},
        "_aFiles":[{"_idRow":99,"_sFile":"pack.zip","_sDownloadUrl":"https://gamebanana.com/dl/99",
        "_sAvState":"done","_sAvResult":"clean","_sAnalysisState":"done","_sAnalysisResult":"ok","_nFilesize":)" +
        std::to_string(zip.size()) + "}]}");
    gb::Job job;
    int downloads = 0;
    gb::Client client(kGameBananaGame, [&](const std::string& url, const gb::Job&, const gb::Sink& sink) -> gb::Response {
        if (url.ends_with("/42/ProfilePage")) sink(profile);
        else if (url == "https://gamebanana.com/dl/99") ++downloads, sink(zip);
        else return {404, {}};
        return {200, {}};
    });
    const auto mod = client.detail(job, 42);
    auto preview = gb::prepare(job, client, owner, mod, mod.files.at(0));
    gb::commit(job, owner, *preview);
    Vfs vfs(&volume);
    vfs.scan_mods(owner + "mods", nullptr);
    data::CarDatabase db;
    CHECK(db.load(vfs));
    const auto course = game::build_course_package(vfs, game::gt3_course_format(), "wet_trial");
    const auto car = game::build_mod_package(db, vfs, "gb_test");
    const auto wheel = game::build_wheel_package(vfs, "gb_rim");
    auto paints = race::load_custom_paints(vfs);
    const auto& list = paints->of("ni0137");
    CHECK(car && wheel && !list.empty());
    if (!car || !wheel || list.empty()) return;
    const auto livery = game::build_livery_package(list.front(), vfs, nullptr, &db);
    CHECK(livery);
    if (!livery) return;
    game::OnlineCar choice;
    choice.car = "gb_test";
    choice.package = sha256_hex(*car);
    choice.livery = sha256_hex(*livery);
    choice.wheels = {{"gb_rim", sha256_hex(*wheel), u32(wheel->size())}};
    race::note_livery_hash(choice.livery, list.front().id);
    const gb::Source source{42, 99};
    const gb::Sources expected{{choice.package, source}, {choice.livery, source}, {choice.wheels.front().hash, source}};
    game::GameBananaSources browser(owner);
    CHECK(browser.car(choice, db, vfs) == expected);
    CHECK(browser.course(vfs, "wet_trial", course.offer.hash) == source);

    using Kind = game::PackageKind;
    std::shared_ptr<gb::Preview> archive;
    downloads = 0;
    auto verify = [&](Kind kind, const std::string& label, const Bytes& blob) {
        game::GameBananaRequest r{kind, source, true, {{label, sha256_hex(blob), u32(blob.size())}}};
        auto got = game::download_packages(job, client, guest, volume, r, archive);
        CHECK(got.size() == 1 && got.front() == blob);
        r.items.front().hash = std::string(64, '0');
        bool refused = false;
        try { game::download_packages(job, client, guest, volume, r, archive); }
        catch (const FormatError&) { refused = true; }
        CHECK(refused);
    };
    verify(Kind::Course, "wet_trial", course.blob);
    verify(Kind::Car, choice.car, *car);
    verify(Kind::Wheels, "gb_rim", *wheel);
    verify(Kind::Livery, "ni0137", *livery);
    CHECK(downloads == 1 && !std::filesystem::exists(guest + "mods"));

    const auto mods = guest + "mods";
    CHECK(game::install_mod_package(*game::parse_mod_package(*car), choice.package, mods, "Test", "Owner"));
    CHECK(game::install_mod_package(*game::parse_wheel_package(*wheel), choice.wheels.front().hash, mods, "Rim", "Owner"));
    CHECK(game::install_livery_package(*game::parse_livery_package(*livery), choice.livery, mods, "Owner"));
    auto files = game::read_course_package(course.blob, vfs, game::gt3_course_format(), "wet_trial");
    CHECK(game::install_mod_package(files, course.offer.hash, mods, "Wet Trial", "Owner"));
    Vfs copy(&volume);
    copy.scan_mods(mods, nullptr);
    data::CarDatabase local;
    CHECK(local.load(copy));
    game::GameBananaSources receipts(guest);
    receipts.installed(Kind::Car, choice.package, choice.car, source, local, copy);
    receipts.installed(Kind::Wheels, choice.wheels.front().hash, "gb_rim", source, local, copy);
    receipts.installed(Kind::Livery, choice.livery, "ni0137", source, local, copy);
    receipts.installed(Kind::Course, course.offer.hash, "wet_trial", source, local, copy);
    race::note_livery_hash(choice.livery, game::downloaded_livery_id(choice.livery));
    game::GameBananaSources restarted(guest);
    CHECK(restarted.car(choice, local, copy) == expected);
    CHECK(restarted.course(copy, "wet_trial", course.offer.hash) == source);
    CHECK(!restarted.course(copy, "wet_trial", std::string(64, '0')));
    CHECK(gb::sources(guest, kGameBananaGame).empty());
}
