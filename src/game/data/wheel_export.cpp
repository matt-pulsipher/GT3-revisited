#include "game/data/wheel_export.h"

#include "base/config.h"
#include "base/file.h"
#include "game/data/car_export.h"
#include "vfs/mod_wheels.h"
#include "vfs/vfs.h"

namespace gt3r::data {

namespace {

// A value of our own making for an ini line: no line breaks, and none of the characters that start
// a section, a value or a comment.
std::string ini_safe(std::string s) {
    for (char& c : s)
        if (c == '=' || c == ';' || c == '[' || c == ']' || c == '\n' || c == '\r') c = '-';
    return std::string(trim(s));
}

bool write_text(const std::string& path, const std::string& text) {
    return write_host_file(path, ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
}

bool fail(std::string* error, const std::string& why) {
    if (error) *error = why;
    return false;
}

std::string definition_path(const std::string& mod_dir, const std::string& rim) {
    return mod_dir + "/wheels/" + stock_wheel_label(rim) + ".ini";
}

} // namespace

std::string stock_wheels_mod_id(std::string_view disc_key) { return "wheels_" + export_suffix(disc_key); }

std::string stock_wheel_label(std::string_view rim) { return std::string(rim) + "_stock"; }

bool can_export_stock_wheel(const Vfs& vfs, const std::string& rim, std::string* why) {
    const std::string label = stock_wheel_label(rim);
    if (!valid_wheel_label(rim) || !valid_wheel_label(label)) return fail(why, "no rim name the wheel shop can use");
    if (vfs.source_of(vfs.wheel_dirs().race + rim) != "disc") return fail(why, "the disc has no rim " + rim);
    if (vfs.source_of(vfs.wheel_dirs().race + label) == "disc") return fail(why, label + " is a wheel of the disc");
    return true;
}

bool stock_wheel_exported(const std::string& mod_dir, const std::string& rim) {
    return valid_wheel_label(rim) && host_path_exists(definition_path(mod_dir, rim));
}

bool export_stock_wheel(const std::string& mod_dir, std::string_view disc_key, const std::string& source,
                        const std::string& rim, const std::string& brand, const std::string& car, std::string* error) {
    const std::string label = stock_wheel_label(rim);
    if (!valid_wheel_label(rim) || !valid_wheel_label(label)) return fail(error, "no rim name the wheel shop can use");
    const std::string maker = ini_safe(brand);
    if (wheel_brand_key(maker).empty()) return fail(error, "no maker to sell it under");
    if (!host_make_dir(mod_dir + "/wheels")) return fail(error, "cannot make " + mod_dir + "/wheels");
    const std::string mod_ini = mod_dir + "/mod.ini";
    if (!host_path_exists(mod_ini)) {
        std::string m = "[mod]\nname = Stock wheels from " + ini_safe(source) + "\nversion = 1\n";
        m += "author = exported with GT3 Revisited\n; only the disc the rims are on\ndiscs = " + ini_safe(std::string(disc_key)) + "\n";
        m += "description = Cars' stock wheels at the wheel shop of " + ini_safe(source) + ".\n";
        if (!write_text(mod_ini, m)) return fail(error, "cannot write " + mod_ini);
    }
    std::string ini;
    if (!car.empty()) ini += "; " + ini_safe(car) + "'s stock wheels\n";
    ini += "[wheel]\nlabel = " + label + "\nbrand = " + maker + "\nmodel = disc:" + rim + "\nfor_sale = yes\n";
    const std::string path = definition_path(mod_dir, rim);
    if (!write_text(path, ini)) return fail(error, "cannot write " + path);
    return true;
}

bool remove_stock_wheel(const std::string& mod_dir, const std::string& rim, std::string* error) {
    if (!valid_wheel_label(rim)) return true;
    const std::string path = definition_path(mod_dir, rim);
    if (host_path_exists(path) && !host_remove(path)) return fail(error, "cannot remove " + path);
    // The mod itself once it sells nothing (and holds nothing of the player's).
    const std::string wheels = mod_dir + "/wheels";
    if (host_is_directory(wheels) && host_dir_entries(wheels).empty()) host_remove(wheels);
    const std::vector<HostDirEntry> left = host_dir_entries(mod_dir);
    if (left.size() == 1 && left[0].name == "mod.ini" && !left[0].dir && host_remove(mod_dir + "/mod.ini"))
        host_remove(mod_dir);
    return true;
}

} // namespace gt3r::data
