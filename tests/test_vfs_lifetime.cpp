// What lets another disc open while something still reads the one being closed on another thread: what reads a
// shared Vfs keeps it (the app's Vfs keeps its disc).

#include "test_framework.h"

#include "disc/volume.h"
#include "menu/flow/menu_set.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>

using namespace gt3r;

namespace {

constexpr size_t kSector = 2048; // (GT3.VOL's, disc/volume.h)

// A GT3.VOL with one file, "a" (4 bytes in sector 1): the header, a root directory and the file's node and name.
class OneFileVolume : public Reader {
public:
    OneFileVolume() : bytes_(kSector + 4, 0) {
        wr(0x00, Volume::kMagic);
        wr(0x08, 0x32);       // the table of contents' size
        wr(0x14, 0x01000000); // the root: a directory
        wr(0x18, 2);          // its parent link and the file
        wr(0x1C, 0x14);
        wr(0x20, 0x24);
        wr(0x24, 0x30); // the file: its name's offset, plain
        wr(0x28, 1);    // sector
        wr(0x2C, 4);    // size
        bytes_[0x30] = u8(~'a');
        bytes_[0x31] = 0xFF;
        std::memcpy(bytes_.data() + kSector, "data", 4);
    }
    u64 size() const override { return bytes_.size(); }
    const std::string& path() const override { return path_; }
    void read_at(u64 offset, void* out, size_t len) override {
        std::memset(out, 0, len);
        if (offset >= bytes_.size()) return;
        std::memcpy(out, bytes_.data() + offset, std::min<size_t>(len, bytes_.size() - size_t(offset)));
    }

private:
    void wr(size_t at, u32 v) {
        for (size_t i = 0; i < 4; ++i) bytes_[at + i] = u8(v >> (8 * i));
    }
    Bytes bytes_;
    std::string path_ = "one file";
};

} // namespace

TEST(vfs_reader_keeps_a_shared_vfs) {
    auto vfs = std::make_shared<Vfs>(nullptr); // (no disc: the mods' lists still read)
    const std::weak_ptr<Vfs> seen = vfs;
    menu::flow::FileReader read = menu::flow::vfs_reader(*vfs);
    vfs.reset();
    CHECK(!seen.expired());
    if (seen.expired()) return;
    CHECK(read(Vfs::kModCarsList).has_value());
    read = nullptr;
    CHECK(seen.expired());
    const Vfs owned(nullptr); // one that is not shared: its owner keeps it, as before
    CHECK(menu::flow::vfs_reader(owned)(Vfs::kModCarsList).has_value());
}

TEST(vfs_disc_stream_keeps_a_shared_vfs) {
    OneFileVolume file;
    Volume vol(file, 0, file.size());
    auto vfs = std::make_shared<Vfs>(&vol);
    const std::weak_ptr<Vfs> seen = vfs;
    std::optional<Vfs::Stream> stream = vfs->open_stream("a");
    CHECK(stream.has_value());
    if (!stream) return;
    vfs.reset();
    CHECK(!seen.expired());
    char data[4] = {};
    stream->read(0, data, 4);
    CHECK(std::string(data, 4) == "data");
    stream.reset();
    CHECK(seen.expired());
}
