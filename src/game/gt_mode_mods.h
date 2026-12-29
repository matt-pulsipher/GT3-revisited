#pragma once

// Mod content in the GT3 menus, as menu content patches (menu/flow/menu_set.h MenuPatches):
// mod cars and makers at the dealers and in the arcade (gt_mode_mods.cpp), mod events on the
// league pages (gt_mode_events_menu.cpp). The helpers below are shared by both.

#include "game/data/car_database.h"
#include "menu/flow/menu_set.h"

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace gt3r::game {

// The disc's car dealers (gt_mode.mbl's "cd/" pages) and where a mod car of a disc maker's name is
// sold (data/mod_car_dealer.h): the dealer of its brand (Car::brand_id: the page holding most of
// the disc's cars of that brand), else its maker's (Car::maker_id) with a warning (no dealer sells
// NISMO's or Spoon's cars: NISSAN's and HONDA's sell them), else none with a warning. A car whose
// maker's name no car of the disc has (a mod maker's: its own dealer; an exported car's maker a mod
// has yet to add) is sold nowhere here. (A donor car naming an unknown maker has the donor's by
// now: data::settle_mod_car_makers.)
class DiscDealers {
public:
    DiscDealers(const data::CarDatabase& db, const menu::MblFile& flow);
    struct Place {
        std::string page;    // "cd/cd_jpn_honda"; empty: no dealer sells it
        std::string warning; // for the Mods page (UTF-8)
    };
    Place place(const data::Car& car) const;

private:
    const data::CarDatabase& db_;
    std::map<u16, std::map<std::string, int>> brand_pages_, maker_pages_; // id -> page -> the disc's cars on it
    std::map<u16, std::map<std::string, int>> maker_names_;               // maker id -> the disc's names for it
};

// The Mods page's warnings about where the mods' cars for sale are sold: (car label, warning).
std::vector<std::pair<std::string, std::string>> mod_car_dealer_warnings(const data::CarDatabase& db,
                                                                         const menu::MblFile& flow);

void install_mod_menu_patches(); // (gt_mode_menu/install.cpp)
void forget_mod_menu_plan();     // (gt_mode_menu/common.cpp: an updated mod can keep its file names)

// Mod events (gt_mode_events_menu.cpp): the flow patch adds each event's series and entry pages
// and its item on a league page; the layout patch gives them the event's picture and texts.
void patch_event_flow(const menu::flow::FileReader& read, menu::MblFile& mbl);
void patch_event_layout(const menu::flow::FileReader& read, menu::MenuScene& scene, const menu::MblFile& mbl);

// Mod wheels (gt_mode_wheels_menu.cpp): the flow patch puts each wheel for sale on its maker's
// wheel shop page (a new maker gets a page and a button on the list of makers); the layout patch
// gives them their tiles, logos and names, and the garage's wheel page every mod wheel's tile.
void patch_wheel_flow(const menu::flow::FileReader& read, menu::MblFile& mbl);
void patch_wheel_layout(const menu::flow::FileReader& read, menu::MenuScene& scene, const menu::MblFile& mbl);

// The leagues of a disc's GT Mode menus, from the flow itself: the pages the series pages (items
// with set_race_code) go back to, in the race map's order (the map: the page they go back to,
// into *map). The Event creator offers them; an event names one (data::ModEventDef::league).
std::vector<std::string> league_pages(const menu::MblFile& mbl, std::string* map = nullptr);
// The page the Custom Events league gets (an event naming no league of the disc goes there).
extern const char* const kCustomLeaguePage;

namespace mod_menu {

bool starts(const std::string& s, const char* p);
std::string lower(std::string s);
// The database with the enabled mods' cars and events, loaded through the set's reader (cached
// per mod list and region); null without mods.
const data::CarDatabase* database(const menu::flow::FileReader& read);
// A mod picture (PNG at `path`) as a scene image; -1 when the file is missing or broken.
int add_picture(menu::MenuScene& scene, const std::string& path);
// Points an image element (and its focused look) at a picture; -1 leaves it showing nothing.
void set_picture(menu::Element& e, int image);
// Turns an image element into `name` in the menu font, centred in its box.
void set_name_text(menu::Element& e, const std::string& name);
void set_text(menu::Element& e, const std::string& text);
menu::Layer* find_layer(menu::Page& p, const std::string& name);
const menu::Element* find_item(const menu::Page& p, const std::string& name);
menu::Page* layout_page(menu::MenuScene& scene, const std::string& name);
const menu::MblPage* page_of(const menu::MblFile& mbl, const std::string& name);
// The first car's (or maker's, or series') item and layers on a page: the template for one more.
struct Slot {
    const menu::Element* item = nullptr;
    const menu::Layer* m = nullptr; // m_01: full-screen picture
    const menu::Layer* s = nullptr; // s_01: texts, logo, price
};
Slot first_slot(const menu::Page& pg, const menu::MblPage& flow);

} // namespace mod_menu

} // namespace gt3r::game
