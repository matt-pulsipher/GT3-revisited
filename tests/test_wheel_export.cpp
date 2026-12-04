// A car's stock wheels at the wheel shop (game/data/wheel_export.h) and the Vfs's rim folders
// (Vfs::WheelDirs). The synthetic tests run everywhere; the disc test needs $GT3R_DISC (any region).

#include "test_framework.h"

#include "base/file.h"
#include "disc/disc.h"
#include "formats/menu/mbl.h"
#include "formats/text/mltx.h"
#include "game/data/car_database.h"
#include "game/data/wheel_export.h"
#include "game/gt_mode_mods.h"
#include "menu/flow/menu_set.h"
#include "vfs/mod_wheels.h"
#include "vfs/vfs.h"

#include <filesystem>

using namespace gt3r;
using namespace gt3r::test;

namespace {

bool write_text(const std::filesystem::path& p, std::string_view text) {
    std::filesystem::create_directories(p.parent_path());
    return write_host_file(p.generic_string(), ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
}

std::string read_text(const std::filesystem::path& p) {
    const std::optional<Bytes> b = read_host_file(p.generic_string());
    return b ? std::string(b->begin(), b->end()) : std::string();
}

} // namespace

// The definitions: one mod per disc, on for that disc only; a definition per rim, in the mod wheel
// format with the disc's rim; removing the last one removes the mod.
TEST(stock_wheel_export_writes_and_removes) {
    CHECK(data::stock_wheels_mod_id("SCES-50858") == "wheels_sces50858");
    CHECK(data::stock_wheels_mod_id("us") == "wheels_us");
    CHECK(data::stock_wheel_label("au0005") == "au0005_stock");

    const std::filesystem::path mod = temp_dir("stock_wheel_export") / "mods" / "wheels_us";
    const std::string dir = mod.generic_string();
    std::string err;
    CHECK(!data::stock_wheel_exported(dir, "au0005"));
    CHECK(data::export_stock_wheel(dir, "us", "Gran Turismo 3 [US]", "au0005", "Audi", "S4", &err));
    CHECK(data::export_stock_wheel(dir, "us", "Gran Turismo 3 [US]", "ni0137", "Nissan", "", &err));
    CHECK(data::stock_wheel_exported(dir, "au0005") && data::stock_wheel_exported(dir, "ni0137"));
    CHECK(!data::export_stock_wheel(dir, "us", "x", "Bad Rim", "Audi", "", &err)); // (no wheel label)
    CHECK(!data::export_stock_wheel(dir, "us", "x", "au0006", "  ", "", &err));      // (no maker)

    const std::string text = read_text(mod / "wheels" / "au0005_stock.ini");
    const ModWheelDef d = parse_mod_wheel(text, "au0005_stock.ini", "wheels_us", dir, false);
    CHECK(d.error.empty());
    CHECK(d.label == "au0005_stock" && d.brand == "Audi" && d.model == "disc:au0005" && d.for_sale);
    CHECK(d.picture.empty() && d.menu.empty() && d.race.empty());
    CHECK(text.find("; S4's stock wheels") == 0);
    CHECK(read_text(mod / "mod.ini").find("discs = us\n") != std::string::npos);

    // The Vfs loads it on its own disc only.
    Vfs vfs(nullptr);
    vfs.scan_mods((mod.parent_path()).generic_string(), nullptr);
    CHECK(vfs.mods().size() == 1 && vfs.mods()[0].for_disc && vfs.mods()[0].wheels.size() == 2);

    CHECK(data::remove_stock_wheel(dir, "au0005", &err));
    CHECK(!data::stock_wheel_exported(dir, "au0005") && data::stock_wheel_exported(dir, "ni0137"));
    CHECK(data::remove_stock_wheel(dir, "au0005", &err)); // (already gone)
    CHECK(data::remove_stock_wheel(dir, "ni0137", &err));
    CHECK(!std::filesystem::exists(mod));

    // A mod holding something of the player's stays.
    CHECK(data::export_stock_wheel(dir, "us", "x", "au0005", "Audi", "", &err));
    write_text(mod / "notes.txt", "mine");
    CHECK(data::remove_stock_wheel(dir, "au0005", &err));
    CHECK(std::filesystem::exists(mod / "notes.txt") && std::filesystem::exists(mod / "mod.ini"));
    CHECK(!std::filesystem::exists(mod / "wheels"));
}

// The rim folders: GT3's by default; another game's serve the mod wheels and resolve their disc rims there.
TEST(vfs_wheel_dirs) {
    const std::filesystem::path mods = temp_dir("vfs_wheel_dirs") / "mods";
    const std::string race = "race rim", menu = "menu rim";
    // (a mod's files stand in for the disc's rims: disc: rims resolve through the whole Vfs)
    write_text(mods / "rims" / "files" / "wheel" / "xx0001", race);
    write_text(mods / "rims" / "files" / "menu" / "wheel" / "xx0001", menu);
    write_text(mods / "rims" / "files" / "wheel" / "lod" / "yy0001", race);
    write_text(mods / "rims" / "files" / "wheel" / "menu" / "yy0001", menu);
    write_text(mods / "rims" / "wheels" / "a_stock.ini", "[wheel]\nbrand = A\nmodel = disc:xx0001\n");
    write_text(mods / "rims" / "wheels" / "b_stock.ini", "[wheel]\nbrand = B\nmodel = disc:yy0001\n");

    Vfs vfs(nullptr);
    CHECK(vfs.wheel_dirs().race == "wheel/" && vfs.wheel_dirs().menu == "menu/wheel/");
    vfs.scan_mods(mods.generic_string(), nullptr);
    auto text = [&](const std::string& p) {
        const std::optional<Bytes> b = vfs.read(p);
        return b ? std::string(b->begin(), b->end()) : std::string("(none)");
    };
    CHECK(text("wheel/a_stock") == race && text("menu/wheel/a_stock") == menu);
    CHECK(text("wheel/b_stock") == "(none)");
    for (const ModWheelDef& d : vfs.mod_wheels())
        CHECK(d.error == (d.label == "b_stock" ? "the disc has no wheel yy0001" : ""));

    vfs.set_wheel_dirs({"wheel/lod/", "wheel/menu/"});
    CHECK(text("wheel/lod/b_stock") == race && text("wheel/menu/b_stock") == menu);
    CHECK(vfs.source_of("wheel/lod/b_stock") == "rims");
    CHECK(!vfs.exists("menu/wheel/b_stock") && text("wheel/a_stock") == "(none)");
    for (const ModWheelDef& d : vfs.mod_wheels())
        CHECK(d.error == (d.label == "a_stock" ? "the disc has no wheel xx0001" : ""));
}

// On the disc: every car's stock rim is a disc wheel named after its body model that the shop does
// not sell; exported, it is served as the disc's own rim and sold on its maker's page with the
// garage's stock-wheel tile.
TEST(stock_wheel_export_disc) {
    Disc* disc = any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Volume& vol = disc->volume();
    data::CarDatabase db;
    CHECK(db.load(vol));
    const std::filesystem::path mods = temp_dir("stock_wheel_export_disc") / "mods";
    auto vfs = std::make_shared<Vfs>(&vol);
    vfs->scan_mods(mods.generic_string(), nullptr);
    size_t cars = 0, sellable = 0;
    std::string rim, maker;
    for (const data::Car& c : db.cars()) {
        const std::string m = db.model_of(c);
        if (m.empty() || c.label.rfind("sample", 0) == 0) continue;
        ++cars;
        CHECK(!db.record(data::TableId::Wheel, m)); // (the shop does not sell it)
        if (!data::can_export_stock_wheel(*vfs, m)) continue;
        ++sellable;
        if (rim.empty()) rim = m, maker = c.maker;
    }
    std::printf("    %zu of %zu cars have stock wheels to sell\n", sellable, cars);
    CHECK(cars > 100 && sellable + 2 >= cars); // (every model but the test car pd0006)
    std::string why;
    CHECK(!data::can_export_stock_wheel(*vfs, "zzz999", &why) && why.find("no rim") != std::string::npos);

    std::string err;
    CHECK(data::export_stock_wheel((mods / data::stock_wheels_mod_id(vfs->disc_key())).generic_string(), vfs->disc_key(),
                                   "test", rim, "Claude Motors", "", &err));
    vfs->scan_mods(mods.generic_string(), nullptr);
    const std::string label = data::stock_wheel_label(rim);
    for (const ModWheelDef& d : vfs->mod_wheels()) CHECK(d.error.empty());
    CHECK(vfs->read("wheel/" + label) == std::optional<Bytes>(vol.read(*vol.find("wheel/" + rim))));
    CHECK(vfs->read("menu/wheel/" + label) == std::optional<Bytes>(vol.read(*vol.find("menu/wheel/" + rim))));

    // The shop: a page for the maker with the wheel; its tile and the garage's are the stock-wheel tile.
    Vfs* v = vfs.get();
    const menu::flow::FileReader read = [v](const std::string& p) { return v->read(p); };
    game::install_mod_menu_patches();
    game::forget_mod_menu_plan();
    std::optional<Bytes> mb = read("menu/gt_mode.mbl");
    CHECK(mb.has_value());
    if (!mb) return;
    menu::MblFile flow = menu::MblFile::parse(*mb);
    menu::flow::menu_patches().flow("gt_mode", read, flow);
    const int page = flow.find_page("at/ws/ws_mod_claudemotors");
    CHECK(page >= 0);
    if (page >= 0) CHECK(flow.pages[size_t(page)].items.size() == 1 && flow.pages[size_t(page)].items[0].name == label + "_link");
    menu::flow::MenuSet set(read, "gt_mode", text::language_code(vfs->language()));
    auto hidden_image = [](const menu::Page& p, const std::string& name) -> int {
        for (const menu::Layer& l : p.layers)
            if (l.name == "hidden")
                for (const menu::Element& e : l.elements)
                    if (e.name == name) return e.image ? int(e.image->image) : -1;
        return -2;
    };
    const menu::flow::MenuSet::PageRef g = set.page("hm/hm_wheel");
    CHECK(g);
    if (g) {
        const int stock = hidden_image(g.layout(), "default_wheel");
        CHECK(stock >= 0 && hidden_image(g.layout(), label) == stock);
    }
    const menu::flow::MenuSet::PageRef s = set.page("at/ws/ws_mod_claudemotors");
    CHECK(s);
    if (s && g) {
        // (the shop's layout file is another: the garage's picture copied into it)
        const int tile = hidden_image(s.layout(), label), stock = hidden_image(g.layout(), "default_wheel");
        CHECK(tile >= 0 && stock >= 0);
        if (tile >= 0 && stock >= 0) {
            const menu::MenuImage& a = s.scene->images()[size_t(tile)];
            const menu::MenuImage& b = g.scene->images()[size_t(stock)];
            CHECK(a.width == b.width && a.height == b.height && a.rgba == b.rgba && !a.rgba.empty());
        }
    }
    (void)maker;
}
