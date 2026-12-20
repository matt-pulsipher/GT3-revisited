#include "vfs/mod_manifest.h"

#include "base/sha256.h"

#include <algorithm>
#include <cstdio>

namespace gt3r::vfs {

std::string mod_relative_path(std::string root, std::string path) {
    std::replace(root.begin(), root.end(), '\\', '/');
    std::replace(path.begin(), path.end(), '\\', '/');
    while (!root.empty() && root.back() == '/') root.pop_back();
    return path.rfind(root + "/", 0) == 0 ? path.substr(root.size() + 1) : path;
}

StructuralModManifest structural_mod_manifest(const std::vector<ModInfo>& mods) {
    StructuralModManifest out;
    out.text = "gt3r-benchmark-mod-manifest-v1\n";
    for (const ModInfo& m : mods) {
        if (!m.active()) continue;
        StructuralModManifestEntry e;
        e.id = m.id, e.name = m.name, e.version = m.version, e.priority = m.priority;
        e.files = m.files.size(), e.cars = m.cars.size(), e.makers = m.makers.size(), e.courses = m.courses.size();
        e.events = m.events.size(), e.liveries = m.liveries.size(), e.textures = m.textures.size();
        e.pcsx2_textures = m.pcsx2_pictures.size(), e.wheels = m.wheels.size();
        out.active.push_back(e);
        out.text += m.id + '\n' + m.version + '\n' + std::to_string(m.priority) + '\n';
        auto add_list = [&](const char* kind, const std::vector<std::string>& list, bool host_relative) {
            out.text += std::string(kind) + '\n';
            for (const std::string& f : list) out.text += (host_relative ? mod_relative_path(m.root, f) : f) + '\n';
        };
        add_list("files", m.files, false);
        add_list("cars", m.cars, true);
        add_list("makers", m.makers, true);
        add_list("courses", m.courses, true);
        add_list("events", m.events, true);
        add_list("liveries", m.liveries, true);
        add_list("wheels", m.wheels, true);
        out.text += "textures\n";
        for (const auto& [key, path] : m.textures) {
            char hex[17];
            std::snprintf(hex, sizeof hex, "%016llx", (unsigned long long)key);
            out.text += std::string(hex) + '\t' + mod_relative_path(m.root, path) + '\n';
        }
        out.text += "pcsx2\n";
        for (const auto& [name, path] : m.pcsx2_pictures) out.text += name + '\t' + mod_relative_path(m.root, path) + '\n';
    }
    out.sha256 = sha256_hex(ByteSpan(reinterpret_cast<const u8*>(out.text.data()), out.text.size()));
    return out;
}

} // namespace gt3r::vfs
