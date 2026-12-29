#include "achievements/disc_hash.h"

#include "disc/iso9660.h"
#include <rc_hash.h>

namespace gt3r::ra {

std::string disc_hash(Reader& disc) {
    rc_hash_iterator_t it{};
    rc_hash_initialize_iterator(&it, "disc.iso", nullptr, 0);
    struct Source {
        Reader& image;
        bool failed = false;
    } source{disc};
    it.userdata = &source;
    auto& cd = it.callbacks.cdreader;
    cd.open_track = nullptr;
    cd.open_track_iterator = [](const char*, u32 track, const rc_hash_iterator_t* i) -> void* {
        return track == 1 ? i->userdata : nullptr;
    };
    cd.first_track_sector = [](void*) -> u32 { return 0; };
    cd.close_track = [](void*) {};
    cd.read_sector = [](void* handle, u32 sector, void* buffer, size_t bytes) -> size_t {
        auto& source = *static_cast<Source*>(handle);
        auto& image = source.image;
        const u64 pos = u64(sector) * kSectorSize;
        if (pos > image.size() || bytes > image.size() - pos) {
            source.failed = true;
            return 0;
        }
        try {
            image.read_at(pos, buffer, bytes);
            return bytes;
        } catch (...) {
            source.failed = true;
            return 0;
        }
    };
    char hash[33]{};
    const bool ok = rc_hash_generate(hash, RC_CONSOLE_PLAYSTATION_2, &it);
    rc_hash_destroy_iterator(&it);
    return ok && !source.failed ? hash : "";
}

} // namespace gt3r::ra
