#pragma once

// Join links (README "Discord"; docs/dev/ONLINE.md "Join links"): a link such as
//   gt3r://join/ABCD-2345                                  the session, through the player's own relay server
//   gt3r://join/ABCD-2345?server=relay.example.org:7650    through this relay server for this session only
// opens the game in Online battle joining that session, as `--join <code>` or a Join from Discord does.
// A web page or a chat can link to it (Discord bot buttons go through an https page that forwards to it).
//
// The scheme is registered for this user when the game starts (platform::discord::register_url_scheme;
// macOS: the bundle's Info.plist). Windows and Linux start the game with the link as its argument; on
// macOS the system gives it to the running copy, or to the one it starts, and SDL passes it on as an
// SDL_EVENT_DROP_FILE.
//
// One copy at a time, as for a Join from Discord: a copy started with a link first offers it to a copy
// already running (hand_over_join_link: one datagram to 127.0.0.1:<port>, answered "OK") and quits when
// that copy took it. The running copy listens on that port (JoinLinkInbox) and opens the link from the
// menus, asking first when it is in another session or the link names a relay server that is not the
// player's own (app/online_lobby.h).
//   UDP 127.0.0.1:<port>   "<scheme> join-link\n<link>"  ->  "OK"
// Only this computer can reach the port, and a link only names a session to join.

#include "base/bytes.h"
#include "net/socket.h"

#include <optional>
#include <string>
#include <string_view>

namespace gt3r::net {

// The game's link scheme and the local port its running copy listens on (each game sets its own
// before it reads the command line; GT3 Revisited's are the default).
struct JoinLinkConfig {
    std::string scheme = "gt3r";
    u16 port = 47629;
};
void set_join_link_config(JoinLinkConfig c);
const JoinLinkConfig& join_link_config();

// "<scheme>://join/<CODE>" with "?server=<server>" when `server` is set; "" for an invalid code.
std::string join_link(std::string_view scheme, const std::string& code, const std::string& server = "");
// A link of `scheme` (case ignored; "<scheme>:join/<CODE>" and a trailing "/" also do): the session code
// (normalized) and the relay server ("" : the player's own). False for anything else, including a server
// with characters a host name or address cannot have.
bool parse_join_link(std::string_view scheme, std::string_view link, std::string& server, std::string& code);
// The same with this game's scheme.
bool is_join_link(std::string_view text);
bool parse_join_link(std::string_view link, std::string& server, std::string& code);

// The hand-over datagram (for tests): the request for `link`, and the link in a request ("" not one).
std::string join_link_request(std::string_view scheme, std::string_view link);
std::string join_link_in_request(std::string_view scheme, std::string_view request);

// Offers `link` to a copy of the game already running on this computer: true when it took it (this
// copy can quit). False at once when none is running (the port is free); else it waits at most
// `wait_ms` for the answer, which a copy busy loading gives late.
bool hand_over_join_link(const std::string& link, int wait_ms = 5000);

// The running copy's side: listens on this game's port while open.
class JoinLinkInbox {
public:
    bool open(std::string* error = nullptr); // false: the port is taken (another copy, or another program)
    void close();
    bool is_open() const { return socket_.is_open(); }
    // Takes the links other copies sent (answering each) and keeps the newest; also add()'s.
    void poll();
    void add(std::string link); // a link that reached this copy another way (macOS)
    std::optional<std::string> take();
    bool waiting() {
        poll();
        return waiting_.has_value();
    }

private:
    UdpSocket socket_;
    std::optional<std::string> waiting_;
};

JoinLinkInbox& join_links(); // the process-wide one

} // namespace gt3r::net
