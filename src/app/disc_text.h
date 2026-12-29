#pragma once

#include "formats/text/charset.h"
#include "vfs/vfs.h"

#include <string>

namespace gt3r {

// Menu labels use the game's two-byte alphabet, even for punctuation in
// otherwise Latin names. Keep decoding out of the per-frame list painters.
inline text::JisTable disc_characters(Vfs& vfs) {
    if (const auto data = vfs.read("font/jis2uni.dat"); data && text::JisTable::is_utbl(*data)) {
        try {
            return text::JisTable::parse(*data);
        } catch (const std::exception&) {
            // The Latin part of the alphabet is usable without this optional table.
        }
    }
    return {};
}

// Database text may hold non-ASCII bytes; the UI font is ASCII. Bytes below 0x80 are kept and each
// UTF-8 lead byte becomes '-'.
inline std::string ascii_text(const std::string& s) {
    std::string out;
    for (unsigned char c : s)
        if (c < 0x80) out += char(c);
        else if ((c & 0xC0) == 0xC0) out += '-';
    return out;
}

} // namespace gt3r
