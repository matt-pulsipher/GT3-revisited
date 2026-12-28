#pragma once

#include "overlay/overlay.h"
#include "vfs/vfs.h"

namespace gt3r::overlay {

// The game names each permission. A mod can label its own options, but cannot
// rename camera access or saving a file to something less specific.
struct MenuLabels {
    const char* section;
    const char* action;
};

inline MenuLabels menu_labels(const auto& feature) {
    if (feature.hook == Hook::EngineCurve) return {"Engine Curve", "Show on Engine Curve"};
    // (One switch covers both camera permissions: cuts between shots and a view's lens and eye.)
    const bool cameras = feature.director || feature.camera;
    if (feature.effects) {
        if (cameras && feature.results) return {"Cameras, effects and results", "Allow cameras, effects and saving results"};
        if (cameras) return {"Cameras and effects", "Allow camera changes and effects"};
        if (feature.results) return {"Effects and results", "Allow effects and save results"};
        return {"Race effects", "Allow particle effects"};
    }
    if (cameras && feature.results) return {"Cameras and results", "Allow camera changes and save results"};
    if (cameras) return {"Race cameras", "Allow camera changes"};
    if (feature.results) return {"Race results", "Save race results"};
    return {"Race display", "Show during races"};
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
