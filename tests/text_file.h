#pragma once

// Writing a test's text file (an INI, a shader), its folders made first.

#include "base/file.h"

#include <filesystem>
#include <string_view>

namespace gt3r::test {

inline bool write_text(const std::filesystem::path& p, std::string_view text) {
    std::filesystem::create_directories(p.parent_path());
    return write_host_file(p.generic_string(), ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
}

} // namespace gt3r::test
