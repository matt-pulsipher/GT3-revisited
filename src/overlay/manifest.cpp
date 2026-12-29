#include "overlay/overlay.h"

#include "base/config.h"

#include <charconv>
#include <set>

namespace gt3r::overlay {

namespace {
bool identifier(std::string_view s) {
    return !s.empty() && s.size() <= 48 &&
           s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == s.npos;
}
bool number(const IniDocument& ini, std::string_view section, const char* key, int& out) {
    const auto s = ini.get(section, key);
    if (!s) return false;
    const auto end = s->data() + s->size();
    const auto [p, ec] = std::from_chars(s->data(), end, out);
    return ec == std::errc{} && p == end && out >= -100000 && out <= 100000;
}
} // namespace

Manifest manifest(const IniDocument& ini) {
    Manifest m;
    auto fail = [&](std::string why) { m.error = std::move(why); return m; };
    // The INI reader combines repeated sections and retains duplicate keys.
    for (const auto& section : ini.sections()) {
        if (section.name != "extension" && section.name != "images" && !section.name.starts_with("settings.")) continue;
        std::set<std::string_view> seen;
        for (const auto& entry : section.entries)
            if (!seen.insert(entry.first).second) return fail("Repeated key in " + section.name);
    }
    const auto api = ini.get("extension", "api");
    if (api != "1" && api != "2") return fail("Supported overlay API versions are 1 and 2.");
    m.broadcast = api == "2";
    const auto type = ini.get("extension", "type");
    if (type == "engine_curve") m.hook = Hook::EngineCurve;
    else if (type != "hud") return fail("Expected type = hud or engine_curve.");
    if (m.broadcast) {
        if (m.hook != Hook::Hud) return fail("API 2 requires type = hud.");
        const auto director = ini.get("extension", "director").value_or("off");
        const auto results = ini.get("extension", "results").value_or("off");
        const auto camera = ini.get("extension", "camera").value_or("off");
        const auto effects = ini.get("extension", "effects").value_or("off");
        if ((director != "on" && director != "off") || (results != "on" && results != "off") ||
            (camera != "on" && camera != "off") || (effects != "on" && effects != "off"))
            return fail("Use on or off for director, camera, effects and results.");
        m.director = director == "on";
        m.results = results == "on";
        m.camera = camera == "on";
        m.effects = effects == "on";
        if (const auto* images = ini.find("images")) {
            for (const auto& [name, file] : images->entries) {
                if (m.images.size() >= 16 || !identifier(name) || !file.ends_with(".png") ||
                    !identifier(std::string_view(file).substr(0, file.size() - 4)))
                    return fail("Use at most 16 named PNGs in the mod folder.");
                m.images.emplace(name, file);
            }
        }
    }
    m.script = ini.get("extension", "script").value_or("main.lua");
    if (!m.script.ends_with(".lua") || !identifier(std::string_view(m.script).substr(0, m.script.size() - 4)))
        return fail("Use a .lua filename in the mod folder.");
    for (const auto& section : ini.sections()) {
        if (!section.name.starts_with("settings.")) continue;
        Setting s;
        s.key = section.name.substr(9);
        if (m.settings.size() >= 16) return fail("At most 16 overlay settings are supported.");
        if (!identifier(s.key)) return fail("Invalid setting name.");
        s.label = ini.get(section.name, "label").value_or(s.key);
        if (s.label.empty() || s.label.size() > 64) return fail("Invalid label for " + s.key);
        const auto kind = ini.get(section.name, "type");
        if (kind == "toggle") {
            s.toggle = true;
            auto def = ini.get(section.name, "default").value_or("off");
            if (def != "on" && def != "off") return fail("Use on or off for " + s.key);
            s.value = def == "on";
        } else if (kind == "slider") {
            if (!number(ini, section.name, "min", s.min) || !number(ini, section.name, "max", s.max) ||
                !number(ini, section.name, "default", s.value) ||
                (ini.get(section.name, "step") && !number(ini, section.name, "step", s.step)) ||
                s.min >= s.max || s.step < 1 || (s.max - s.min) % s.step || s.count() > 201 ||
                s.value < s.min || s.value > s.max || (s.value - s.min) % s.step)
                return fail("Invalid range, step or default for " + s.key);
        } else return fail("Use toggle or slider for " + s.key);
        m.settings.push_back(std::move(s));
    }
    return m;
}

const char* Extension::permissions() const {
    if (hook == Hook::EngineCurve) return "Adds details to the power and torque graph.";
    if (effects) {
        if ((camera || director) && results) return "Can add effects, change cameras and replace your saved race report offline.";
        if (camera || director) return "Can add effects and change cameras offline.";
        if (results) return "Can add effects offline and replace your saved race report.";
        return "Can read contacts and add particle effects in offline races and replays.";
    }
    if (camera && results) return "Can change the camera offline and replace your saved race report.";
    if (camera && director) return "Can switch views and change the camera's lens and position offline.";
    if (camera) return "Can change the camera's lens and position slightly in offline races and replays.";
    if (director && results) return "Can switch views offline and replace your saved race report.";
    if (director) return "Can switch views while you watch an offline race or replay.";
    if (results) return "Saves offline results to race-results.json, replacing the last report.";
    if (broadcast) return "Shows race information while you drive, watch or replay a race.";
    return "Shows information on your screen during a race.";
}

void Extension::allow(IniDocument& config, bool on) const {
    if (on && available()) config.set(section, "approved", digest);
    else config.remove(section, "approved");
}

void Extension::set(IniDocument& config, size_t index, int choice) const {
    if (index >= settings.size()) return;
    const auto& s = settings[index];
    if (choice >= 0 && choice < s.count()) config.set(section, "value." + s.key, std::to_string(s.min + choice * s.step));
}

} // namespace gt3r::overlay
