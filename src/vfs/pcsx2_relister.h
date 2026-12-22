#pragma once

// Registered PCSX2 packs listed again in the background. Reading the mods folder takes a registered pack's pictures
// from the listing its mod keeps (texture_pack::kPcsx2ListingFile; ModInfo::pcsx2_from_listing), so the game starts
// and the Mods screen opens without listing the pack. This lists those packs again on a thread of its own and hands
// the pictures to the Vfs, which keeps the new listing: pictures added to or removed from the pack since are used
// from then on.

#include <memory>

namespace gt3r {

class Vfs;

class Pcsx2Relister {
public:
    Pcsx2Relister();
    ~Pcsx2Relister();
    Pcsx2Relister(const Pcsx2Relister&) = delete;
    Pcsx2Relister& operator=(const Pcsx2Relister&) = delete;

    // Starts listing the packs of `vfs` whose pictures came from their listings; nothing when none did, or while a
    // listing is still going (finish starts the rest when it is done).
    void start(const Vfs& vfs);
    // On the thread that owns `vfs`, each frame: gives it the packs listed since (Vfs::set_pcsx2_pictures). True when
    // its textures changed: Vfs::textures() then has the new pictures.
    bool finish(Vfs& vfs);
    bool running() const;
    // Waits until the listing started is done (tests).
    void wait() const;

private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace gt3r
