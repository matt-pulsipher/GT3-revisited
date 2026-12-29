#include "achievements/client.h"

#include "achievements/account.h"
#include "achievements/disc_hash.h"
#include "base/app_identity.h"

#include <SDL3/SDL_platform.h>
#include <rc_client.h>
#include <rc_consoles.h>

#include <algorithm>
#include <chrono>
#include <deque>
#include <future>
#include <map>
#include <utility>

namespace gt3r::ra {

namespace {

std::string user_agent(rc_client_t* client) {
    char clause[80]{};
    rc_client_get_user_agent_clause(client, clause, sizeof clause);
    std::string name = app_identity().name;
    std::erase(name, ' ');
    return name + "/" + app_identity().version + " (" + SDL_GetPlatform() + ") " + clause;
}

struct Call {
    Request request;
    rc_client_server_callback_t callback;
    void* data;
};

} // namespace

struct Client::Impl {
    rc_client_t* client = nullptr;
    Transport transport;
    std::deque<Call> calls;
    std::future<Response> response;
    std::string agent, path, username, saved_user, message;
    bool interactive = false, remember = false, logging_in = false, loading = false, ready = false;
    bool disconnected = false, unloading = false;
    Reader* disc = nullptr;
    Init initialize;
    std::unique_ptr<Memory> ram;
    std::deque<Notice> notices;
    double remaining = 0;
    std::map<u32, std::string> challenges;
    Notice progress;

    static Impl& self(rc_client_t* client) { return *static_cast<Impl*>(rc_client_get_userdata(client)); }
    static u32 read(u32 address, u8* buffer, u32 bytes, rc_client_t* client) {
        auto& ram = self(client).ram;
        return ram ? ram->read(address, buffer, bytes) : 0;
    }

    static void send(const rc_api_request_t* request, rc_client_server_callback_t callback, void* data, rc_client_t* client) {
        auto& s = self(client);
        s.calls.push_back({{request->url, request->post_data ? request->post_data : "", s.agent}, callback, data});
    }

    // Only the HTTPS call leaves the game thread. Complete each request
    // exactly once, even when unloading a game during login or shutdown.
    void pump(bool finishing = false) {
        while (!calls.empty()) {
            if (!response.valid()) {
                try {
                    response = std::async(std::launch::async, [req = std::move(calls.front().request), http = transport]() {
                        if (req.url != "https://retroachievements.org/dorequest.php" || req.body.empty())
                            return Response{400, R"({"Success":false,"Error":"Unexpected request"})"};
                        return http(req);
                    });
                } catch (...) {}
            }
            if (response.valid() && !finishing && response.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            Response result;
            if (response.valid()) {
                try { result = response.get(); } catch (...) {}
            }
            const Call call = std::move(calls.front());
            calls.pop_front();
            if (result.status == 0) result = {RC_API_SERVER_RESPONSE_RETRYABLE_CLIENT_ERROR, "Connection failed"};
            const rc_api_server_response_t reply{result.body.c_str(), result.body.size(), result.status};
            call.callback(&reply, call.data);
        }
    }

    void notify(std::string title, std::string detail) {
        if (notices.empty()) remaining = 4;
        notices.push_back({std::move(title), std::move(detail)});
    }

    static void event(const rc_client_event_t* e, rc_client_t* client) {
        auto& s = self(client);
        const auto* a = e->achievement;
        switch (e->type) {
        case RC_CLIENT_EVENT_ACHIEVEMENT_TRIGGERED:
            s.challenges.erase(a->id);
            s.notify("Achievement unlocked   +" + std::to_string(a->points), a->title);
            break;
        case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_SHOW: s.challenges[a->id] = a->title; break;
        case RC_CLIENT_EVENT_ACHIEVEMENT_CHALLENGE_INDICATOR_HIDE: s.challenges.erase(a->id); break;
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_SHOW:
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_UPDATE: s.progress = {a->title, a->measured_progress}; break;
        case RC_CLIENT_EVENT_ACHIEVEMENT_PROGRESS_INDICATOR_HIDE: s.progress = {}; break;
        case RC_CLIENT_EVENT_GAME_COMPLETED: s.notify("RetroAchievements", "All achievements unlocked"); break;
        case RC_CLIENT_EVENT_DISCONNECTED:
            s.disconnected = true;
            s.notify("RetroAchievements offline", "Retrying pending unlocks");
            break;
        case RC_CLIENT_EVENT_RECONNECTED:
            s.disconnected = false;
            s.notify("RetroAchievements", "Unlocks synced");
            break;
        case RC_CLIENT_EVENT_SERVER_ERROR: s.notify("RetroAchievements", "The server rejected a request."); break;
        }
    }

    void clear_ui() {
        notices.clear();
        progress = {};
        challenges.clear();
    }

    static void loaded(int result, const char*, rc_client_t* client, void*) {
        auto& s = self(client);
        if (result == RC_ABORTED) return;
        s.loading = false;
        const auto* game = rc_client_get_game_info(client);
        if (result == RC_NO_GAME_LOADED || result == RC_NOT_FOUND)
            s.message = "No RetroAchievements set for this disc.";
        else if (result != RC_OK || !game || game->console_id != RC_CONSOLE_PLAYSTATION_2)
            s.message = "Could not load achievements. Try again.";
        else {
            rc_client_user_game_summary_t summary{};
            rc_client_get_user_game_summary(client, &summary);
            s.ready = summary.num_core_achievements != 0;
            s.message = s.ready ? game->title : "No achievements for this disc.";
            if (s.ready) {
                s.notify("RetroAchievements   /   Casual", std::to_string(summary.num_unlocked_achievements) + " of " +
                         std::to_string(summary.num_core_achievements) + " unlocked");
                return;
            }
        }
        s.notify("RetroAchievements", s.message);
    }

    void load() {
        if (!disc || username.empty() || loading || ready || unloading) return;
        if (!initialize) {
            message = "This disc has no supported memory layout.";
            return;
        }
        const std::string hash = disc_hash(*disc);
        if (hash.empty()) {
            message = "Could not identify this disc. Try again.";
            return;
        }
        ram = std::make_unique<Memory>();
        initialize(*ram); // rc_client validates addresses before the first frame
        loading = true;
        message = "Loading achievements...";
        rc_client_begin_load_game(client, hash.c_str(), loaded, nullptr);
    }

    static void logged_in(int result, const char*, rc_client_t* client, void*) {
        auto& s = self(client);
        s.logging_in = false;
        const auto* user = rc_client_get_user_info(client);
        if (result != RC_OK || !user) {
            if (result == RC_INVALID_CREDENTIALS || result == RC_EXPIRED_TOKEN) {
                Account::forget(s.path);
                s.saved_user.clear();
                s.message = "Sign in again with your RetroAchievements username and password.";
            } else {
                s.message = "Sign-in failed. Check your connection and try again.";
            }
            if (result != RC_ABORTED) s.notify("RetroAchievements", s.message);
            return;
        }
        s.username = user->username;
        if (s.remember && !Account{user->username, user->token}.save(s.path))
            s.notify("RetroAchievements", "Could not save this login. Signed in for this session.");
        s.message = "Open a supported disc to load achievements.";
        s.load();
    }

    void login(const Account& account, const std::string& password) {
        if (!interactive || logging_in || !username.empty()) return;
        if (!client) {
            client = rc_client_create(read, send);
            if (!client) {
                message = "RetroAchievements is unavailable.";
                return;
            }
            rc_client_set_hardcore_enabled(client, 0);
            rc_client_set_userdata(client, this);
            rc_client_set_event_handler(client, event);
            agent = user_agent(client);
        }
        logging_in = true;
        message = "Signing in...";
        if (!account.token.empty())
            rc_client_begin_login_with_token(client, account.username.c_str(), account.token.c_str(), logged_in, nullptr);
        else
            rc_client_begin_login_with_password(client, account.username.c_str(), password.c_str(), logged_in, nullptr);
    }

    void unload() {
        // Let rcheevos deliver completion and indicator events while the
        // set is still current, even if there is no next gameplay frame.
        if (ready || unloading) rc_client_reset(client);
        rc_client_unload_game(client);
        unloading = false;
    }

    void stop() {
        if (client) {
            if (logging_in || loading) rc_client_logout(client);
            pump(true); // deliver in-flight awards before freeing their callback data
            unload();
            rc_client_destroy(client);
            client = nullptr;
        }
        ram.reset();
        username.clear();
        saved_user.clear();
        logging_in = loading = ready = false;
        disconnected = unloading = false;
        clear_ui();
    }
};

Client::Client() : impl_(std::make_unique<Impl>()) {}
Client::~Client() { shutdown(); }

void Client::start(std::string directory, bool interactive, Transport transport) {
    auto& s = *impl_;
    s.stop();
    s.interactive = interactive;
    s.transport = std::move(transport);
    s.path = interactive ? Account::path_for(directory) : "";
    s.message = "Sign in to load this disc's achievements.";
    if (interactive) retry();
}

void Client::shutdown() {
    impl_->stop();
    impl_->disc = nullptr;
    impl_->initialize = {};
    impl_->interactive = false;
}

void Client::sign_in(std::string_view username, std::string_view password, bool remember) {
    auto& s = *impl_;
    if (!s.interactive || busy() || signed_in() || username.empty() || password.empty()) return;
    s.remember = remember;
    s.saved_user.clear();
    if (!remember) Account::forget(s.path);
    s.login({std::string(username), {}}, std::string(password));
}

void Client::sign_out() {
    auto& s = *impl_;
    if (!s.interactive) return;
    s.stop();
    s.message = Account::forget(s.path) ? "Signed out." : "Could not remove the saved login.";
}

void Client::retry() {
    auto& s = *impl_;
    if (!s.interactive || busy() || active()) return;
    if (signed_in()) return s.load();
    const Account account = Account::read(s.path);
    // When a saved login cannot reach the server, let the player retry
    // it or remove it without entering a password or restarting the app.
    s.saved_user = account.username;
    if (!account.token.empty()) {
        s.remember = true;
        s.login(account, {});
    }
}

void Client::open_disc(Reader& image, Init init) {
    close_disc();
    impl_->disc = &image;
    impl_->initialize = std::move(init);
    impl_->load();
}

void Client::close_disc() {
    auto& s = *impl_;
    // The last award response can complete the old game's set. Keep its
    // SDK session alive until outstanding requests and scheduled retries
    // finish. The old image and live memory are released immediately.
    s.unloading = (s.ready || s.unloading) && (s.disconnected || !s.calls.empty());
    if (s.client && !s.unloading) s.unload();
    s.loading = s.ready = false;
    s.disc = nullptr;
    s.initialize = {};
    s.ram.reset();
    s.clear_ui();
    if (s.unloading) s.message = "Syncing unlocks from the previous disc...";
    else if (signed_in()) s.message = "Open a supported disc to load achievements.";
}

void Client::idle(double seconds) {
    auto& s = *impl_;
    if (!s.client) return;
    s.pump();
    rc_client_idle(s.client);
    if (s.unloading && !s.disconnected && s.calls.empty()) {
        s.unload();
        s.message = "Open a supported disc to load achievements.";
        s.load();
    }
    if (!s.notices.empty() && (s.remaining -= seconds) <= 0) {
        s.notices.pop_front();
        s.remaining = 4;
    }
}

Memory* Client::memory() { return active() ? impl_->ram.get() : nullptr; }
void Client::frame() { if (active()) rc_client_do_frame(impl_->client); }
void Client::reset_progress() { if (active()) rc_client_reset(impl_->client); }
bool Client::busy() const { return impl_->loading || impl_->logging_in; }
bool Client::signed_in() const { return !impl_->username.empty(); }
bool Client::sync_pending() const { return impl_->disconnected || impl_->unloading; }
bool Client::active() const { return impl_->ready; }
const std::string& Client::account() const { return signed_in() ? impl_->username : impl_->saved_user; }
const std::string& Client::status() const { return impl_->message; }

std::vector<Achievement> Client::list() const {
    std::vector<Achievement> result;
    if (!active()) return result;
    auto* list = rc_client_create_achievement_list(impl_->client, RC_CLIENT_ACHIEVEMENT_CATEGORY_CORE,
                                                    RC_CLIENT_ACHIEVEMENT_LIST_GROUPING_PROGRESS);
    if (!list) return result;
    for (u32 i = 0; i < list->num_buckets; ++i) {
        const auto& bucket = list->buckets[i];
        for (u32 j = 0; j < bucket.num_achievements; ++j) {
            const auto& a = *bucket.achievements[j];
            result.push_back({a.id, a.points, a.title, a.description, a.measured_progress,
                              a.unlocked != RC_CLIENT_ACHIEVEMENT_UNLOCKED_NONE,
                              a.state == RC_CLIENT_ACHIEVEMENT_STATE_DISABLED, impl_->challenges.contains(a.id),
                              a.bucket == RC_CLIENT_ACHIEVEMENT_BUCKET_UNSYNCED});
        }
    }
    rc_client_destroy_achievement_list(list);
    return result;
}

const Notice* Client::notice() const {
    if (!impl_->notices.empty()) return &impl_->notices.front();
    return impl_->progress.title.empty() ? nullptr : &impl_->progress;
}

std::string Client::challenge() const {
    if (impl_->challenges.empty()) return {};
    const size_t count = impl_->challenges.size();
    return impl_->challenges.begin()->second + (count > 1 ? "  +" + std::to_string(count - 1) : "");
}

} // namespace gt3r::ra
