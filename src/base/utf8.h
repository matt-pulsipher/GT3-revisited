#pragma once

#include "base/bytes.h"

#include <string_view>

namespace gt3r {

// Well-formed UTF-8: shortest forms, no surrogates, nothing above U+10FFFF.
inline bool valid_utf8(std::string_view s) {
    for (size_t i = 0; i < s.size();) {
        const u8 c = u8(s[i]);
        if (c < 0x80) {
            ++i;
            continue;
        }
        size_t n;
        u32 cp;
        if (c >= 0xC2 && c <= 0xDF) n = 1, cp = c & 0x1F;
        else if (c >= 0xE0 && c <= 0xEF) n = 2, cp = c & 0x0F;
        else if (c >= 0xF0 && c <= 0xF4) n = 3, cp = c & 0x07;
        else return false;
        if (s.size() - i <= n) return false;
        for (size_t k = 1; k <= n; ++k) {
            const u8 t = u8(s[i + k]);
            if ((t & 0xC0) != 0x80) return false;
            cp = cp << 6 | (t & 0x3F);
        }
        if ((n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
        i += n + 1;
    }
    return true;
}

} // namespace gt3r
