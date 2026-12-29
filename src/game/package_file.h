#pragma once

// What car packages (game/mod_package.h) and wheel packages (game/wheel_package.h) share: the blob (an 8-byte magic,
// the label, a u8 file count, then each file's path, u32 size and data), its structure checks, and the helpers both use.

#include "game/mod_package.h"

#include <optional>
#include <string>

namespace gt3r::game::package_file {

struct Format {
    const char* magic;  // 8 bytes
    const char* kind;   // "car" / "wheel", in messages
    const char* folder; // the definition is <folder>/<label>.ini
    size_t max_files;
    size_t max_ini;                          // the definition's size cap
    bool (*valid_label)(const std::string&); // checked before the file count; nullptr: any label
};

// The blob, its files sorted with the definition first (`definition` true for its path), then by path, so the same
// package always hashes the same.
Bytes serialize(ModPackage p, const char (&magic)[8], bool (*definition)(const std::string& path));
// Structure only (magic, label, counts, sizes, paths, file types).
std::optional<ModPackage> parse(ByteSpan blob, const Format& f, std::string* error);

// A path's extension, lower case.
std::string ext_of(const std::string& path);
// `m` into *error (when given); false.
bool fail(std::string* error, const std::string& m);
// Host path -> path relative to `root` ('/' separated), empty when outside it.
std::string relative_to(const std::string& root, const std::string& path);

} // namespace gt3r::game::package_file
