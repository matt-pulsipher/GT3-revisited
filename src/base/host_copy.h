#pragma once

// Whole folders of the player's files copied to a new place (the save folder, when another is chosen).

#include "base/bytes.h"

#include <string>
#include <vector>

namespace gt3r {

// A file, or a folder with everything in it, to copy to `to`, which must not be there yet.
struct HostCopy {
    std::string from, to;
    std::vector<std::string> files{}; // the files copied, as paths below `from`
};
// Makes all these copies, or none: when one fails, what was copied is removed again. The originals
// only get read. Folders more than `levels` deep are left out. On macOS, iOS and Linux true means that
// everything is on the drive, flushed as a whole instead of file by file; until then a copy has another
// name (`to` + kUnfinishedCopy), so that one cut off is never taken for a finished one.
bool host_copy_new(std::vector<HostCopy>& copies, int levels = 1000);
inline constexpr const char* kUnfinishedCopy = ".unfinished-copy";
// How often host_copy_new has flushed a whole drive (its tests: not once for each file).
u64 host_drive_flushes();

} // namespace gt3r
