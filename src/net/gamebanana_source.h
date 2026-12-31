#pragma once

#include <map>
#include <string>

namespace gt3r::gb {
// A hint only. Never send a local path or accept a peer-supplied URL.
struct Source {
    int submission = 0, file = 0;
    explicit operator bool() const { return submission > 0 && file > 0; }
    bool operator==(const Source&) const = default;
};
using Sources = std::map<std::string, Source>; // installed folder -> original file
} // namespace gt3r::gb
