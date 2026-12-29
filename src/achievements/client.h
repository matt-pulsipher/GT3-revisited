#pragma once

#include "achievements/http.h"
#include "achievements/memory.h"
#include "base/reader.h"

#include <memory>
#include <vector>

namespace gt3r::ra {

struct Achievement {
    u32 id, points;
    std::string title, description, progress;
    bool unlocked, unsupported, challenge, pending;
};

struct Notice {
    std::string title, detail;
};

// One client per app, one active disc at a time. rcheevos owns trigger
// history, session heartbeats, retries and both kinds of prior unlocks.
class Client {
public:
    Client();
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;

    // Scripted runs and benchmarks never read credentials or contact RA.
    void start(std::string directory, bool interactive, Transport transport = post);
    void shutdown();
    void sign_in(std::string_view username, std::string_view password, bool remember);
    void sign_out();
    void retry();

    // The disc stays alive until close_disc(). With no supported address
    // layout the app passes an empty initializer and no session is started.
    using Init = std::function<void(Memory&)>;
    void open_disc(Reader& image, Init init);
    void close_disc();
    void idle(double seconds); // every app update, including while paused
    Memory* memory();          // non-null only for an active, identified set
    void frame();              // once per game tick, after publishing state
    void reset_progress();     // discontinuity, e.g. loading a different save

    bool busy() const;
    bool signed_in() const;
    bool sync_pending() const;
    bool active() const;
    const std::string& account() const; // display name, including a saved login while offline
    const std::string& status() const;
    std::vector<Achievement> list() const;
    const Notice* notice() const;
    std::string challenge() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gt3r::ra
