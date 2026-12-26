#pragma once

// Discord status (issue 233; README "Discord"): "Playing GT3 Revisited" on the player's Discord
// profile with what they are doing, e.g. "Arcade · Tsukuba Circuit" / "Mazda RX-7 Type RS · Lap 2/5".
//
// Off unless the player turns it on (Settings -> General, [discord] status = on). The text comes
// from the top screen (Screen::presence; the screen below answers when the top one does not),
// asked about once a second. The elapsed time is the session's: from when the status starts
// (launch, or turning it on) until another disc is opened from the library. The client
// (platform/discord_presence.h) talks only to the Discord app on the same computer. Desktop
// builds only; --shot runs leave Discord alone unless GT3R_DISCORD=1.
//
// [discord] app_id: another Discord application to show as (the default is GT3 Revisited's).
// Joining from Discord: in an online battle through a relay server, the status carries the session
// as a public party with a join secret (net::join_secret: the code and the relay server), so the
// profile has a Join button and friends can be invited from a chat (anyone with the code can join
// anyway: there is nothing to ask). A Join clicked on this computer opens Online battle from the
// main menus and joins (the lobby asks first when it is in another session). Discord starts the
// game for a Join when it is not running (the launch registered at the start).
//
// [discord] join_code = on: in an online battle through a relay server, the second line also shows
// the session code ("Hosting · Code ABCD-2345"), so friends can join with it. Off by default.

#include "net/rendezvous.h"
#include "platform/discord_presence.h"

#include <optional>
#include <string>

namespace gt3r {

class App;

// What a screen says it is: two short lines (UTF-8) and, online, the session's players.
struct PresenceText {
    std::string details;               // first line
    std::string state;                 // second line ("" none)
    int party_size = 0, party_max = 0; // "(2 of 6)" after the second line (0: none)
};

class Presence {
public:
    void startup(App& app, bool allowed); // `allowed` false: never connects (--shot runs)
    // Every frame: asks the screens about once a second. `menus`: the top screen is one the update
    // dialog may open over (Screen::update_prompts), so a Join from Discord may open Online battle.
    void frame(App& app, bool menus);
    void shutdown();                      // clears the status and disconnects

    static bool supported() { return platform::DiscordPresence::supported(); }
    bool enabled(App& app) const; // [discord] status (default off)
    void set_enabled(App& app, bool on);
    bool show_join_code(App& app) const; // [discord] join_code (default off)
    void set_show_join_code(App& app, bool on);
    std::string status_text() const; // one line for Settings

    // Joining from Discord, for the online lobby (platform::DiscordPresence's secret), or a join link opened while the
    // game runs (net/join_link.h).
    std::optional<std::string> take_join();

private:
    void apply(App& app);

    platform::DiscordPresence client_;
    bool allowed_ = false;
    double next_ask_ = 0;     // seconds (SDL ticks)
    std::string disc_;        // the disc the clock started for (DiscInfo::key, "" none)
    long long since_ = 0;     // Unix seconds: the session's start
    [[maybe_unused]] unsigned android_link_frames_ = 0; // Android: frames since the activity was last asked for a link
};

Presence& discord_status(); // the process-wide one

// The session code added to a status's second line ("Hosting · Code ABCD-2345"); "" adds nothing.
inline void add_join_code(PresenceText& t, const std::string& code) {
    if (!code.empty()) t.state += (t.state.empty() ? "" : " · ") + std::string("Code ") + net::format_code(code);
}

} // namespace gt3r
