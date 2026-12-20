#pragma once

// Deterministic structural manifest of the active mod set. The manifest is diagnostic identity metadata for benchmarks
// and suspend checkpoints; compatibility is decided by the consumed program/data/course fingerprints, not by this list.

#include "base/bytes.h"
#include "vfs/vfs.h"

#include <string>
#include <vector>

namespace gt3r::vfs {

struct StructuralModManifestEntry {
    std::string id, name, version;
    int priority = 0;
    size_t files = 0, cars = 0, makers = 0, courses = 0, events = 0, liveries = 0, textures = 0, pcsx2_textures = 0,
           wheels = 0;
};

struct StructuralModManifest {
    static constexpr const char* kKind = "structural-v1";
    std::string text;
    std::string sha256;
    std::vector<StructuralModManifestEntry> active;
};

// Active mods in Vfs order, with host paths rewritten relative to each mod root so neither the text nor the hash names a
// folder of the player's own. The same input mods produce the same text/hash on every platform.
StructuralModManifest structural_mod_manifest(const std::vector<ModInfo>& mods);
// A path inside `root` made relative to it, with '/' separators; unchanged when outside the root.
std::string mod_relative_path(std::string root, std::string path);

} // namespace gt3r::vfs
