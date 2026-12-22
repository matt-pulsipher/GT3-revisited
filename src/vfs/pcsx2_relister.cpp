#include "vfs/pcsx2_relister.h"

#include "base/log.h"
#include "formats/pcsx2_textures.h"
#include "vfs/vfs.h"

#include <SDL3/SDL_timer.h>

#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace gt3r {

struct Pcsx2Relister::State {
    struct Pack {
        std::string id, folder;
        std::vector<std::pair<std::string, std::string>> pictures;
        double seconds = 0;
    };
    mutable std::mutex mu;
    mutable std::condition_variable cv;
    bool running = false;
    std::vector<Pack> done; // (listed, not yet handed over)
};

Pcsx2Relister::Pcsx2Relister() : state_(std::make_shared<State>()) {}

Pcsx2Relister::~Pcsx2Relister() = default;

void Pcsx2Relister::start(const Vfs& vfs) {
    std::vector<State::Pack> packs;
    for (const ModInfo& m : vfs.mods())
        if (m.pcsx2_from_listing) packs.push_back({m.id, m.pcsx2_folder, {}, 0});
    if (packs.empty()) return;
    {
        std::lock_guard lock(state_->mu);
        if (state_->running) return;
        state_->running = true;
    }
    // Detached: a pack's listing can take long through a documents provider, and it never holds up the game's exit.
    // The thread only touches its own shared state.
    std::thread([st = state_, packs = std::move(packs)]() mutable {
        for (State::Pack& p : packs) {
            const Uint64 t0 = SDL_GetTicksNS();
            p.pictures = texture_pack::pcsx2_pictures_in(p.folder);
            p.seconds = double(SDL_GetTicksNS() - t0) / 1e9;
        }
        std::lock_guard lock(st->mu);
        for (State::Pack& p : packs) st->done.push_back(std::move(p));
        st->running = false;
        st->cv.notify_all();
    }).detach();
}

bool Pcsx2Relister::finish(Vfs& vfs) {
    std::vector<State::Pack> done;
    {
        std::lock_guard lock(state_->mu);
        if (state_->done.empty()) return false;
        done.swap(state_->done);
    }
    bool changed = false;
    for (State::Pack& p : done) {
        const size_t found = p.pictures.size();
        const bool now = vfs.set_pcsx2_pictures(p.id, p.folder, std::move(p.pictures));
        LOG_INFO("Mod %s: its PCSX2 pack listed again in %.1f s: %zu pictures%s", p.id.c_str(), p.seconds, found,
                 now ? ", which change its textures" : "");
        changed = changed || now;
    }
    start(vfs); // (packs of a Vfs read since this listing began)
    return changed;
}

bool Pcsx2Relister::running() const {
    std::lock_guard lock(state_->mu);
    return state_->running;
}

void Pcsx2Relister::wait() const {
    std::unique_lock lock(state_->mu);
    state_->cv.wait(lock, [&] { return !state_->running; });
}

} // namespace gt3r
