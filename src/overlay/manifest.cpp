#include "overlay/overlay.h"

#include "base/config.h"

#include <set>

namespace gt3r::overlay {

namespace {
bool identifier(std::string_view s) {
    return !s.empty() && s.size() <= 48 &&
           s.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == s.npos;
}
} // namespace

Manifest manifest(const IniDocument& ini) {
    Manifest m;
    auto fail = [&](std::string why) { m.error = std::move(why); return m; };
    // The INI reader combines repeated sections and retains duplicate keys.
    for (const auto& section : ini.sections()) {
        if (section.name != "extension" && section.name != "images" && !option_id(section.name)) continue;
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
        for (const Permission& p : permission_list()) {
            const auto value = ini.get("extension", p.key).value_or("off");
            if (value != "on" && value != "off") return fail(std::string("Use on or off for ") + p.key + ".");
            m.*p.on = value == "on";
        }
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
    try {
        m.settings = mod_options(ini);
    } catch (const FormatError& e) {
        return fail(e.what());
    }
    return m;
}

std::span<const Permission> permission_list() {
    // In the order the player reads them. The camera permissions share a switch, so they share their name.
    static constexpr Permission list[] = {
        {&Permissions::events, "events", "Event hooks", "Allow event changes",
         "Can add races to existing events offline. Can also show race information.", "events", "event changes",
         "add races to existing events"},
        {&Permissions::gtauto, "gtauto", "GT Auto hooks", "Allow GT Auto changes",
         "Can offer to replace your current car for credits in GT Auto offline. Can also show race information.", "GT Auto",
         "GT Auto changes", "offer to replace your current car for credits in GT Auto"},
        {&Permissions::director, "director", "Race cameras", "Allow camera changes",
         "Can switch views while you watch an offline race or replay.", "cameras", "camera changes", "switch views"},
        {&Permissions::camera, "camera", "Race cameras", "Allow camera changes",
         "Can change the camera's lens and position slightly in offline races and replays.", "cameras", "camera changes",
         "change the camera's lens and position"},
        {&Permissions::effects, "effects", "Race effects", "Allow particle effects",
         "Can read contacts and add particle effects in offline races and replays.", "effects", "particle effects",
         "add particle effects"},
        {&Permissions::results, "results", "Race results", "Save race results",
         "Saves offline results to race-results.json, replacing the last report.", "results", "save results",
         "replace your saved race report"},
    };
    return list;
}

std::string joined(std::span<const std::string_view> parts) {
    std::string out;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i) out += i + 1 == parts.size() ? " and " : ", ";
        out += parts[i];
    }
    return out;
}

std::string Extension::permissions() const {
    if (hook == Hook::EngineCurve) return "Adds details to the power and torque graph.";
    std::vector<std::string_view> abilities;
    const char* only = nullptr;
    for (const Permission& p : permission_list())
        if (this->*p.on) abilities.push_back(p.ability), only = p.summary;
    if (abilities.size() > 1) return "Can " + joined(abilities) + " offline. Can also show race information.";
    if (only) return only;
    if (broadcast) return "Shows race information while you drive, watch or replay a race.";
    return "Shows information on your screen during a race.";
}

void Extension::allow(IniDocument& config, bool on) const {
    if (on && available()) config.set(section, "approved", digest);
    else config.remove(section, "approved");
}

} // namespace gt3r::overlay
