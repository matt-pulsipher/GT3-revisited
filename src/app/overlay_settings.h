#pragma once

#include "overlay/overlay.h"
#include "vfs/vfs.h"

#include <algorithm>

namespace gt3r::overlay {

// The game names each permission. A mod can label its own options, but cannot
// rename camera access or saving a file to something less specific.
struct MenuLabels {
    std::string section;
    std::string action;
};

inline MenuLabels menu_labels(const auto& feature) {
    if (feature.hook == Hook::EngineCurve) return {"Engine Curve", "Show on Engine Curve"};
    // One switch allows everything the mod asks for, so it names all of it.
    std::vector<std::string_view> topics, changes;
    MenuLabels only{"Race display", "Show during races"};
    for (const Permission& p : permission_list()) {
        if (!(feature.*p.on) || std::find(topics.begin(), topics.end(), p.topic) != topics.end()) continue;
        topics.push_back(p.topic), changes.push_back(p.change);
        only = {p.section, p.action};
    }
    if (topics.size() < 2) return only;
    std::string section = joined(topics);
    std::string action = "Allow " + (topics.size() > 2 ? section : joined(changes)); // (longer lists do not fit the row)
    if (section[0] >= 'a' && section[0] <= 'z') section[0] = char(section[0] - 'a' + 'A');
    return {std::move(section), std::move(action)};
}

inline constexpr const char* trust_notice = "This mod runs code. Only turn it on if you trust the author.";

// A mod with no other content needs just one switch. Mixed packs must let
// players use the data files without granting permission to run code.
inline bool standalone(const ModInfo& m) {
    return m.overlay && m.files.empty() && m.cars.empty() && m.makers.empty() && m.courses.empty() &&
           m.events.empty() && m.liveries.empty() && m.wheels.empty() && m.shaders.empty() &&
           !m.pcsx2_registered && m.texture_count() == 0;
}

} // namespace gt3r::overlay
