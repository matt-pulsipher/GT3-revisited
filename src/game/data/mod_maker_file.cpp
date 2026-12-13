#include "game/data/mod_maker_file.h"

#include "base/config.h"

#include <algorithm>
#include <cctype>
#include <set>
#include <utility>

namespace gt3r::data {

namespace {

constexpr std::pair<const char*, const char*> kGt3Regions[] = {{"jp", "JP"}, {"us", "US"}, {"gr", "DE"}, {"fr", "FR"},
                                                               {"it", "IT"}, {"uk", "GB"}, {"bel", "BE"}, {"aus", "AU"}};

bool valid_key(const std::string& k) {
    if (k.empty() || k.size() > 40) return false;
    for (char c : k)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    return true;
}

std::string to_upper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

} // namespace

const std::vector<std::string>& mod_maker_countries() {
    static const std::vector<std::string> k = {"JP", "US", "GB", "DE", "FR", "IT", "AU", "KR", "BE", "NL", "SE", "ES"};
    return k;
}

bool is_mod_maker_country(std::string_view code) {
    const auto& k = mod_maker_countries();
    return std::find(k.begin(), k.end(), code) != k.end();
}

std::string country_of_gt3_region(std::string_view region) {
    for (const auto& [r, c] : kGt3Regions)
        if (region == r) return c;
    return {};
}

std::string gt3_region_of_country(std::string_view country) {
    for (const auto& [r, c] : kGt3Regions)
        if (country == c) return r;
    return {};
}

std::optional<ModMakerFile> parse_mod_maker_file(std::string_view text, const std::string& key, std::string* error,
                                                 std::vector<std::string>* warnings) {
    auto fail = [&](const std::string& m) -> std::optional<ModMakerFile> {
        if (error) *error = m;
        return std::nullopt;
    };
    auto warn = [&](const std::string& w) {
        if (warnings) warnings->push_back(w);
    };
    ModMakerFile m;
    m.key = to_lower(key);
    if (!valid_key(m.key)) return fail("the file's name is the maker's key: letters, digits and _ only, up to 40 (" + key + ")");
    const IniDocument ini = IniDocument::parse(text);
    std::set<std::string> seen;
    for (const IniDocument::Section& sec : ini.sections())
        for (const auto& [key_raw, val_raw] : sec.entries) {
            const std::string k = to_lower(key_raw), v = ini_value_text(val_raw);
            if (to_lower(sec.name) != "maker") {
                warn("[" + sec.name + "] " + k + ": not read (a maker file has [maker] only)");
                continue;
            }
            std::string* field = k == "name"          ? &m.name
                                 : k == "country"     ? &m.country
                                 : k == "region"      ? &m.region
                                 : k == "description" ? &m.description
                                 : k == "icon"        ? &m.icon
                                 : k == "logo"        ? &m.logo
                                 : k == "background"  ? &m.background
                                 : k == "kind"        ? &m.kind
                                 : k == "shop"        ? &m.shop
                                                      : nullptr;
            if (!field) {
                warn("[maker] " + k + ": not a key of a maker file");
                continue;
            }
            if (!seen.insert(k).second) {
                warn("[maker] " + k + ": given again; the first is used");
                continue;
            }
            *field = v;
        }
    m.country = to_upper(m.country);
    m.region = to_lower(m.region);
    m.kind = to_lower(m.kind);
    if (m.name.empty()) return fail("[maker] needs a name");
    if (!m.country.empty() && !m.region.empty() && country_of_gt3_region(m.region) != m.country)
        warn("[maker] region " + m.region + " and country " + m.country + " differ: the country is used");
    return m;
}

} // namespace gt3r::data
