// Where mod cars are sold and which maker and brand they get (game/data/mod_car_dealer.h,
// game::DiscDealers). The choice runs everywhere; the disc test needs $GT3R_DISC.
#include "test_framework.h"

#include "base/file.h"
#include "disc/volume.h"
#include "game/data/car_database.h"
#include "game/data/car_export.h"
#include "game/data/mod_car_dealer.h"
#include "game/data/mod_cars.h"
#include "game/gt_mode_mods.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <filesystem>
#include <set>

using namespace gt3r;
using namespace gt3r::test;

TEST(mod_car_dealer_choice) {
    CHECK(data::maker_match_key(" Tommy kaira ") == data::maker_match_key("TommyKaira"));
    CHECK(data::maker_match_key("Mine's") == "mines" && data::maker_match_key("MINES") == data::maker_match_key("Mine's") &&
          data::maker_match_key("Tom's") == data::maker_match_key("toms") && data::maker_match_key("Mercedes-Benz") == "mercedesbenz");
    CHECK(!data::usual_ids({}));
    // The most common numbers; a tie goes to the first seen.
    const std::optional<data::MakerIds> u = data::usual_ids({{25, 27, -1}, {25, 28, -1}, {25, 27, -1}});
    CHECK(u && u->maker == 25 && u->brand == 27);
    const std::optional<data::MakerIds> tie = data::usual_ids({{24, 24, -1}, {25, 24, -1}});
    CHECK(tie && tie->maker == 24);

    const std::set<std::string> brands = {"toyota", "nissan"}, others = {"spoon"}, makers = {"toyota", "nissan", "honda"};
    auto sells = [&](data::DealerShelf s, const std::string& key) {
        if (s == data::DealerShelf::Brand) return brands.count(key) > 0;
        if (s == data::DealerShelf::BrandOther) return others.count(key) > 0;
        return makers.count(key) > 0;
    };
    // The brand's own dealer, no warning.
    data::DealerChoice c = data::choose_dealer({"toyota", "TOYOTA"}, {"toyota", "TOYOTA"}, sells);
    CHECK(c.shelf == data::DealerShelf::Brand && c.key == "toyota" && c.warning.empty());
    // The brand's other list (a game's tuners' complete cars), no warning.
    c = data::choose_dealer({"spoon", "Spoon"}, {"honda", "HONDA"}, sells);
    CHECK(c.shelf == data::DealerShelf::BrandOther && c.key == "spoon" && c.warning.empty());
    // No dealer of the brand: its maker's, with a warning.
    c = data::choose_dealer({"nismo", "NISMO"}, {"nissan", "NISSAN"}, sells);
    CHECK(c.shelf == data::DealerShelf::Maker && c.key == "nissan" && c.warning == "no dealer sells NISMO's cars: sold at NISSAN's");
    // A maker with no brand of its own, or with the maker's own name: no warning.
    c = data::choose_dealer({"", ""}, {"honda", "HONDA"}, sells);
    CHECK(c.shelf == data::DealerShelf::Maker && c.warning.empty());
    c = data::choose_dealer({"b13", "HONDA"}, {"honda", "HONDA"}, sells);
    CHECK(c.shelf == data::DealerShelf::Maker && c.warning.empty());
    // No dealer at all.
    c = data::choose_dealer({"tesla", "TESLA"}, {"tesla", "TESLA"}, sells);
    CHECK(c.shelf == data::DealerShelf::None && c.key.empty() && c.warning.find("no dealer sells TESLA's cars") == 0);
}

namespace {

// The numbers most of the disc's cars named `maker` have.
std::optional<data::MakerIds> disc_ids(const data::CarDatabase& db, const std::string& maker) {
    std::vector<data::MakerIds> of;
    for (const data::Car& c : db.cars())
        if (!db.mod_car(c.label) && data::maker_match_key(c.maker) == data::maker_match_key(maker))
            of.push_back({c.maker_id, c.brand_id, -1});
    return data::usual_ids(of);
}

std::string replace_line(std::string text, const std::string& key, const std::string& line) {
    const size_t at = text.find("\n" + key + " = ");
    if (at == std::string::npos) return text + "\n[car]\n" + line + "\n";
    const size_t end = text.find('\n', at + 1);
    return text.replace(at + 1, end - at - 1, line);
}

bool write_text(const std::string& path, const std::string& text) {
    return write_host_file(path, ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
}

} // namespace

// A car file's maker naming a tuner (a brand: NISMO, Spoon) or a maker: the car gets the numbers of the disc's cars of
// that name, and is sold at its brand's dealer, else at its maker's with a warning, else nowhere with a warning. An
// exported car naming its own maker keeps its record's brand; a donor car naming none keeps the donor's.
TEST(mod_car_brand_dealer_disc) {
    Disc* disc = any_region_disc();
    if (!disc) SKIP("GT3R_DISC not set");
    Vfs vfs(&disc->volume());
    data::CarDatabase src;
    CHECK(src.load(vfs));
    const std::optional<Bytes> mb = vfs.read("menu/gt_mode.mbl");
    CHECK(mb.has_value());
    if (!mb) return;
    const menu::MblFile flow = menu::MblFile::parse(*mb);

    // A tuner's car of the disc no dealer sells (its brand on no dealer page), and the names involved.
    std::set<u16> dealer_brands, dealer_makers;
    for (const menu::MblPage& pg : flow.pages)
        if (pg.name.rfind("cd/", 0) == 0)
            for (const menu::MblItem& it : pg.items) {
                std::string l = it.name;
                if (!src.car(l) && !l.empty() && l[0] == '_') l.erase(0, 1);
                if (const data::Car* c = it.action == "set_car_code" ? src.car(l) : nullptr)
                    dealer_brands.insert(c->brand_id), dealer_makers.insert(c->maker_id);
            }
    std::string tuner; // e.g. "Spoon"
    const data::Car* tuner_car = nullptr;
    for (const data::Car& c : src.cars()) {
        const std::optional<data::MakerIds> ids = disc_ids(src, c.maker);
        if (ids && !dealer_brands.count(u16(ids->brand)) && dealer_makers.count(u16(ids->maker)) && c.maker != "-" &&
            ids->maker == c.maker_id && ids->brand == c.brand_id && tuner.empty())
            tuner = c.maker, tuner_car = &c;
    }
    CHECK(tuner_car != nullptr);
    if (!tuner_car) return;
    std::string maker_name; // the tuner's maker's name, as the disc's dealer cars of that maker have it
    for (const data::Car& c : src.cars())
        if (c.maker_id == tuner_car->maker_id && dealer_brands.count(c.brand_id) && maker_name.empty()) maker_name = c.maker;
    std::printf("  a tuner no dealer sells: %s (%s, maker %u brand %u); its maker's name %s\n", tuner.c_str(), tuner_car->label.c_str(),
                tuner_car->maker_id, tuner_car->brand_id, maker_name.c_str());

    // The cars: an exported tuner car (naming its own maker, then its maker's), and donor cars naming the tuner, the
    // tuner's maker, nothing, and a maker the disc has no cars of.
    const std::filesystem::path dir = temp_dir("mod_car_dealer");
    const std::string mod = (dir / data::export_mod_id(vfs.disc_key())).string();
    auto read = [&](const std::string& p) { return vfs.read(p); };
    std::string err;
    const std::optional<data::CarExport> e = data::export_car(src, read, tuner_car->label, mod, vfs.disc_key(), "Test", &err);
    CHECK(e.has_value());
    if (!e) return;
    const std::string ini = mod + "/cars/" + e->label + ".ini";
    const std::optional<Bytes> exported = read_host_file(ini);
    CHECK(exported.has_value());
    const std::string text(exported->begin(), exported->end());
    const std::string own_maker = text::game_text_to_utf8(tuner, nullptr), other_maker = text::game_text_to_utf8(maker_name, nullptr);
    // (The same file naming the tuner's maker: loaded into a database of its own, its records being the same car's.)
    const std::string as_maker = mod + "/cars/" + e->label + "_maker.ini";
    CHECK(write_text(as_maker, replace_line(text, "maker", "maker = " + other_maker)));
    std::string donor; // a car of a brand a dealer sells
    for (const data::Car& c : src.cars())
        if (donor.empty() && dealer_brands.count(c.brand_id)) donor = c.label;
    auto donor_car = [&](const std::string& label, const std::string& maker) {
        const std::string path = mod + "/cars/" + label + ".ini";
        CHECK(write_text(path, "[car]\nlabel = " + label + "\nname = " + label + "\ndonor = " + donor + "\n" +
                                   (maker.empty() ? "" : "maker = " + maker + "\n") + "price = 1000\n"));
        return path;
    };
    const std::vector<std::string> files = {ini, donor_car("test_tuner", own_maker), donor_car("test_maker", other_maker),
                                            donor_car("test_none", ""), donor_car("test_nobody", "No Such Maker")};
    data::CarDatabase db;
    CHECK(db.load(vfs));
    data::load_mod_car_files(db, files, data::export_mod_id(vfs.disc_key()));
    data::settle_mod_car_makers(db); // (CarDatabase::load's, after every mod)
    data::CarDatabase db_m;
    CHECK(db_m.load(vfs));
    data::load_mod_car_files(db_m, {as_maker}, data::export_mod_id(vfs.disc_key()));
    for (const data::CarDatabase* x : {&db, &db_m})
        for (const std::string& m : x->mod_car_errors()) std::printf("    %s\n", m.c_str());
    CHECK(db.mod_car_errors().empty() && db_m.mod_car_errors().empty());

    const data::Car* rec = db.car(e->label);
    const data::Car* rec_m = db_m.car(e->label);
    const data::Car* t = db.car("test_tuner");
    const data::Car* m = db.car("test_maker");
    const data::Car* none = db.car("test_none");
    const data::Car* nobody = db.car("test_nobody");
    const data::Car* d = src.car(donor);
    CHECK(rec && rec_m && t && m && none && nobody && d);
    if (!rec || !rec_m || !t || !m || !none || !nobody || !d) return;
    const std::optional<data::MakerIds> tuner_ids = disc_ids(src, tuner), maker_ids = disc_ids(src, maker_name);
    CHECK(tuner_ids && maker_ids && tuner_ids->brand != maker_ids->brand);
    // The exported car keeps its record's numbers; naming its maker, it takes the maker's.
    CHECK(rec->maker_id == tuner_car->maker_id && rec->brand_id == tuner_car->brand_id);
    CHECK(rec_m->maker_id == u16(maker_ids->maker) && rec_m->brand_id == u16(maker_ids->brand));
    // Donor cars: the tuner's numbers, the maker's, the donor's (none named, or a name the disc has no cars of).
    CHECK(t->maker_id == u16(tuner_ids->maker) && t->brand_id == u16(tuner_ids->brand));
    CHECK(m->maker_id == u16(maker_ids->maker) && m->brand_id == u16(maker_ids->brand));
    CHECK(none->maker_id == d->maker_id && none->brand_id == d->brand_id);
    // A name the game does not know: the donor's maker, its name too, with a warning.
    CHECK(nobody->maker_id == d->maker_id && nobody->brand_id == d->brand_id && nobody->maker == d->maker);
    CHECK(std::any_of(db.mod_car_warnings().begin(), db.mod_car_warnings().end(), [&](const std::string& w) {
        return w.ends_with(data::not_a_maker_warning("No Such Maker"));
    }));

    // Where they are sold: the tuner's at its maker's dealer, with a warning; the maker's at its own; the one naming an
    // unknown maker at its donor's.
    const game::DiscDealers dealers(db, flow);
    const game::DiscDealers::Place pt = dealers.place(*t), pm = dealers.place(*m), pr = dealers.place(*rec), pn = dealers.place(*nobody);
    std::printf("  %s: %s (%s); %s: %s; %s: %s (%s)\n", t->label.c_str(), pt.page.c_str(), pt.warning.c_str(), m->label.c_str(),
                pm.page.c_str(), nobody->label.c_str(), pn.page.c_str(), pn.warning.c_str());
    CHECK(!pm.page.empty() && pm.warning.empty());
    CHECK(pt.page == pm.page && pt.warning == data::sold_at_maker_warning(own_maker, other_maker));
    CHECK(pr.page == pm.page && !pr.warning.empty());
    CHECK(!pn.page.empty() && pn.page == dealers.place(*d).page);
    // The Mods page's dealer warnings: the tuner's cars.
    const auto warnings = game::mod_car_dealer_warnings(db, flow);
    auto warned = [&](const std::string& label) {
        return std::any_of(warnings.begin(), warnings.end(), [&](const auto& w) { return w.first == label; });
    };
    CHECK(warned("test_tuner") && warned(e->label) && !warned("test_maker"));
    std::filesystem::remove_all(dir);
}
