// Mod maker files (game/data/mod_maker_file.h) and how GT3 places their makers
// (data::load_mod_maker_file). No disc needed.
#include "test_framework.h"

#include "base/file.h"
#include "game/data/car_database.h"
#include "game/data/mod_cars.h"
#include "game/data/mod_maker_file.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace gt3r;

namespace {

std::optional<data::ModMakerFile> parse(std::string_view text, std::vector<std::string>* warns = nullptr, std::string* err = nullptr,
                                        const std::string& key = "acme") {
    return data::parse_mod_maker_file(text, key, err, warns);
}

bool has(const std::vector<std::string>& lines, const std::string& text) {
    return std::find(lines.begin(), lines.end(), text) != lines.end();
}

// A maker file written to the test's folder and loaded into an empty database (no disc).
struct Loaded {
    data::CarDatabase db;
    std::string file;
    const data::ModMaker* maker() const { return db.mod_makers().empty() ? nullptr : &db.mod_makers()[0]; }
    std::vector<std::string> warnings() const {
        std::vector<std::string> out;
        for (const std::string& w : db.mod_car_warnings())
            if (w.rfind(file + ": ", 0) == 0) out.push_back(w.substr(file.size() + 2));
        return out;
    }
    std::string error() const {
        for (const std::string& e : db.mod_car_errors())
            if (e.rfind(file + ": ", 0) == 0) return e.substr(file.size() + 2);
        return {};
    }
};

std::unique_ptr<Loaded> load(const std::string& name, std::string_view text) {
    auto out = std::make_unique<Loaded>();
    out->file = test::temp_dir("mod_maker_" + name).generic_string() + "/makers/" + name + ".ini";
    std::filesystem::create_directories(std::filesystem::path(out->file).parent_path());
    write_host_file(out->file, ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
    data::load_mod_maker_file(out->db, out->file, "test");
    return out;
}

} // namespace

TEST(mod_maker_file_parse) {
    // Both spellings of the place, comments after values and before the section, any case of keys.
    std::vector<std::string> w;
    auto m = parse("; a maker\n[maker]\nName = Voltra   ; what the pages show\nregion = US ; jp, us...\ndescription = No.1 #comment\n"
                   "icon = images/i.png\nlogo = images/l.png\nbackground = images/b.png\n",
                   &w);
    CHECK(m && m->key == "acme" && m->name == "Voltra" && m->region == "us" && m->country.empty());
    CHECK(m && m->description == "No.1" && m->icon == "images/i.png" && m->logo == "images/l.png" && m->background == "images/b.png");
    CHECK(w.empty());
    m = parse("[maker]\nname = Voltra\ncountry = kr\n", &w);
    CHECK(m && m->country == "KR" && m->region.empty() && w.empty());

    // Region and country together: both kept; a warning only when they name different places.
    w.clear();
    m = parse("[maker]\nname = V\nregion = gr\ncountry = DE\n", &w);
    CHECK(m && m->region == "gr" && m->country == "DE" && w.empty());
    m = parse("[maker]\nname = V\nregion = uk\ncountry = US\n", &w);
    CHECK(m && m->country == "US" && has(w, "[maker] region uk and country US differ: the country is used"));

    // Unknown keys and sections: warned, the file still read. A key given again: its first value.
    w.clear();
    m = parse("top = 1\n[maker]\nname = First\nname = Second\nwebsite = x\n[dealer]\nprice = 3\n", &w);
    CHECK(m && m->name == "First");
    CHECK(has(w, "[] top: not read (a maker file has [maker] only)"));
    CHECK(has(w, "[maker] name: given again; the first is used"));
    CHECK(has(w, "[maker] website: not a key of a maker file"));
    CHECK(has(w, "[dealer] price: not read (a maker file has [maker] only)"));
    CHECK(w.size() == 4);

    // kind and shop come through for each game to judge.
    w.clear();
    m = parse("[maker]\nname = V\nkind = Tuner\nshop = images/s.png\n", &w);
    CHECK(m && m->kind == "tuner" && m->shop == "images/s.png" && w.empty());

    // The key: the file's name, lower case, a-z 0-9 _, up to 40 characters.
    std::string err;
    CHECK(parse("[maker]\nname = V\n", nullptr, &err, "Big_Maker_2")->key == "big_maker_2");
    CHECK(parse("[maker]\nname = V\n", nullptr, &err, std::string(40, 'a')));
    CHECK(!parse("[maker]\nname = V\n", nullptr, &err, std::string(41, 'a')));
    CHECK(!parse("[maker]\nname = V\n", nullptr, &err, "big-maker") && err.find("the file's name is the maker's key") == 0);
    CHECK(!parse("[maker]\nname = V\n", nullptr, &err, ""));
    // A name is needed.
    CHECK(!parse("[maker]\nregion = us\n", nullptr, &err) && err == "[maker] needs a name");

    // The code lists.
    CHECK(data::mod_maker_countries().size() == 12 && data::is_mod_maker_country("SE") && !data::is_mod_maker_country("se"));
    CHECK(data::country_of_gt3_region("gr") == "DE" && data::country_of_gt3_region("uk") == "GB" && data::country_of_gt3_region("de").empty());
    CHECK(data::gt3_region_of_country("AU") == "aus" && data::gt3_region_of_country("BE") == "bel" && data::gt3_region_of_country("KR").empty());
}

TEST(mod_maker_file_gt3_places) {
    // A file as published mods write it: region, pictures, comments; loaded with no warning.
    auto l = load("tesla", "; the USA page\n[maker]\nname = TESLA ; matches the cars\nregion = us ; jp, us...\ndescription = Electric.\n"
                           "icon = images/t_icon.png ; 51x27\nbackground = images/t_bg.png\nlogo = images/t_logo.png\n");
    CHECK(l->maker() && l->maker()->id == "tesla" && l->maker()->name == "TESLA" && l->maker()->region == "us");
    CHECK(l->maker() && l->maker()->icon.size() > 20 && l->maker()->icon.ends_with("/images/t_icon.png"));
    CHECK(l->maker() && l->maker()->background.ends_with("/images/t_bg.png") && l->maker()->logo.ends_with("/images/t_logo.png"));
    CHECK(l->maker() && l->maker()->icon.find("/makers/") == std::string::npos); // (from the mod's folder)
    CHECK(l->warnings().empty() && l->error().empty());

    // Each country GT3 has a page for, and its region.
    const std::pair<const char*, const char*> places[] = {{"JP", "jp"}, {"US", "us"}, {"DE", "gr"}, {"FR", "fr"},
                                                          {"IT", "it"}, {"GB", "uk"}, {"BE", "bel"}, {"AU", "aus"}};
    for (const auto& [country, region] : places) {
        l = load("by_country", std::string("[maker]\nname = X\ncountry = ") + country + "\n");
        CHECK(l->maker() && l->maker()->region == region && l->warnings().empty());
    }
    // The country wins over the region.
    l = load("both", "[maker]\nname = X\nregion = uk\ncountry = it\n");
    CHECK(l->maker() && l->maker()->region == "it" && l->warnings().size() == 1);
    // Countries GT3 has no page for, and codes that are none: not loaded.
    for (const char* c : {"KR", "NL", "SE", "ES"}) {
        l = load("no_page", std::string("[maker]\nname = X\nregion = us\ncountry = ") + c + "\n");
        CHECK(!l->maker() && l->error() == std::string("GT3 has no page for ") + c);
    }
    l = load("bad_country", "[maker]\nname = X\ncountry = XX\n");
    CHECK(!l->maker() && l->error().find("[maker] country XX: not one of") == 0);
    l = load("bad_region", "[maker]\nname = X\nregion = de\n");
    CHECK(!l->maker() && l->error() == "[maker] region de: not one of jp, us, gr, fr, it, uk, bel, aus");
    l = load("nowhere", "[maker]\nname = X\n");
    CHECK(!l->maker() && l->error().find("[maker] needs a country") == 0);
    l = load("no_name", "[maker]\nregion = us\n");
    CHECK(!l->maker() && l->error() == "[maker] needs a name");

    // Unknown keys: warned, the maker loaded.
    l = load("extra", "[maker]\nname = X\nregion = fr\nwebsite = x\n");
    CHECK(l->maker() && has(l->warnings(), "[maker] website: not a key of a maker file"));

    // A tuner: an ordinary dealer when it has a place, else not loaded. A shop: not used.
    l = load("tuner", "[maker]\nname = X\ncountry = JP\nkind = tuner\nshop = images/s.png\n");
    CHECK(l->maker() && l->maker()->region == "jp");
    CHECK(has(l->warnings(), "GT3 has no tuners' hall: an ordinary dealer") && has(l->warnings(), "[maker] shop: not used in GT3"));
    l = load("tuner_nowhere", "[maker]\nname = X\nkind = tuner\n");
    CHECK(!l->maker() && l->error() == "GT3 has no tuners' hall");
    l = load("maker_kind", "[maker]\nname = X\nregion = jp\nkind = maker\n");
    CHECK(l->maker() && l->warnings().empty());
    l = load("odd_kind", "[maker]\nname = X\nregion = jp\nkind = garage\n");
    CHECK(l->maker() && has(l->warnings(), "[maker] kind garage: not maker or tuner; an ordinary dealer"));
}
