#pragma once

#include "formats/text/charset.h"
#include "vfs/vfs.h"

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

} // namespace gt3r
