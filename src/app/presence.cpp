#include "app/presence.h"

#include "app/app.h"
#include "app/online_lobby.h"
#include "app/screen_online.h"
#include "base/config.h"
#include "base/log.h"
#include "net/join_link.h"
#include "net/rendezvous.h"
#include "net/session.h"
#include "platform/android_activity.h"

#include <SDL3/SDL.h>

#include <ctime>
#include <thread>

namespace gt3r {

namespace {

// GT3 Revisited's Discord application (owned by the project's Discord team): its name is the
// "Playing ..." line, and its "logo" art asset the picture.
constexpr const char* kAppId = "1570301497529344040";
constexpr const char* kLogo = "logo";
constexpr double kAskEvery = 1.0; // seconds

std::string app_id(App& app) {
    std::string id = app.config().get("discord", "app_id").value_or("");
    return id.empty() ? kAppId : id;
}

} // namespace

Presence& discord_status() {
    static Presence p;
    return p;
}

bool Presence::enabled(App& app) const {
    return to_lower(app.config().get("discord", "status").value_or("off")) == "on";
}

void Presence::set_enabled(App& app, bool on) {
    app.config().set("discord", "status", on ? "on" : "off");
    app.save_config();
    apply(app);
}

bool Presence::show_join_code(App& app) const {
    return to_lower(app.config().get("discord", "join_code").value_or("off")) == "on";
}

void Presence::set_show_join_code(App& app, bool on) {
    app.config().set("discord", "join_code", on ? "on" : "off");
    app.save_config();
    next_ask_ = 0; // at once
}

void Presence::startup(App& app, bool allowed) {
    allowed_ = allowed && supported();
    // Join links (gt3r://join/<CODE>; net/join_link.h), with or without the status: registered for this user (in the
    // background: Linux runs xdg-mime), and taken from copies started with one while this one runs.
    if (allowed_) {
        std::thread([] {
            if (!platform::discord::register_url_scheme(net::join_link_config().scheme, "GT3 Revisited"))
                LOG_WARN("Could not register the %s:// join links", net::join_link_config().scheme.c_str());
        }).detach();
        std::string error;
        if (!net::join_links().open(&error)) LOG_WARN("Join links from other copies: %s", error.c_str());
    }
    apply(app);
}

void Presence::apply(App& app) {
    if (allowed_ && enabled(app)) {
        if (!client_.running()) { // the session's clock starts
            since_ = (long long)std::time(nullptr);
            disc_ = app.disc() ? app.disc()->info().key : "";
        }
        client_.start(app_id(app), true); // (and how Discord starts the game for a Join)
        next_ask_ = 0; // say what we are doing at once
    } else {
        client_.stop();
    }
}

void Presence::shutdown() {
    client_.stop();
    net::join_links().close();
}

void Presence::frame(App& app, bool menus) {
    // A join link opened while the game runs (net/join_link.h), from the menus as a Join from Discord (in an open lobby,
    // OnlineLobby takes it instead). Other copies' links are answered every frame, so they never start a second copy.
    net::join_links().poll();
#if defined(SDL_PLATFORM_ANDROID)
    // Android opens a link in this activity (GT3Activity.takeJoinLink), at launch or while it runs.
    if (++android_link_frames_ % 30 == 0) {
        std::string link = platform::with_activity_method("takeJoinLink", "()Ljava/lang/String;", [](JNIEnv* env, jobject act, jmethodID m) {
            return platform::take_java_string(env, static_cast<jstring>(env->CallObjectMethod(act, m)));
        });
        if (!link.empty()) net::join_links().add(std::move(link));
    }
#endif
    if (menus && app.disc() && net::join_links().waiting()) {
        std::string server, code;
        if (net::parse_join_link(net::join_links().take().value_or(""), server, code)) {
            request_launch_session({LaunchSession::Kind::Join, code, server, true});
            app.push(make_online_lobby_screen());
        }
    }
    if (!client_.running()) return;
    // A Join clicked in Discord from the menus: Online battle opens and joins through the friend's relay server (in an
    // open lobby, OnlineLobby takes it instead).
    if (menus && app.disc() && client_.join_waiting()) {
        std::string server, code;
        if (net::parse_join_secret(client_.take_join().value_or(""), server, code)) {
            request_launch_session({LaunchSession::Kind::Join, code, server});
            app.push(make_online_lobby_screen());
        }
    }
    const double now = double(SDL_GetTicks()) / 1000.0;
    if (now < next_ask_) return;
    next_ask_ = now + kAskEvery;

    PresenceText t;
    if (!app.screen_presence(t) || t.details.empty()) t = {"In the menus", "", 0, 0};
    const net::Session& s = net::online();
    const bool relayed = s.joined() && !s.session_code().empty();
    if (relayed && show_join_code(app)) add_join_code(t, s.session_code());
    // The clock is the session's, as for a game Discord finds itself: it starts again only with
    // another disc (from the library), the nearest thing to starting another game.
    const std::string disc = app.disc() ? app.disc()->info().key : "";
    if (disc != disc_) {
        disc_ = disc;
        since_ = (long long)std::time(nullptr);
    }
    platform::DiscordActivity a;
    a.details = t.details;
    a.state = t.state;
    a.start = since_;
    a.large_image = kLogo;
    a.large_text = "GT3 Revisited " + net::this_game_version().to_string();
    a.party_size = t.party_size;
    a.party_max = t.party_max;
    if (relayed) { // the session as a party friends can join from Discord
        if (a.party_max <= 0) a.party_size = int(s.players().size()), a.party_max = net::kMaxPlayers;
        a.party_id = "gt3r-" + s.session_code();
        a.join_secret = net::join_secret(s.server_text(), s.session_code());
        a.public_party = true; // (the code lets anyone in: no asking)
    }
    client_.set(a);
}

std::optional<std::string> Presence::take_join() {
    if (std::optional<std::string> secret = client_.take_join()) return secret;
    return net::join_links().take();
}

std::string Presence::status_text() const {
    if (!supported()) return "Not on this device";
    if (!client_.running()) return "Off";
    return client_.status();
}

} // namespace gt3r
