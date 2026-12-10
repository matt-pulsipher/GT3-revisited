// Join links (net/join_link.h): gt3r://join/<CODE>, read from the command line, registered as the game's URL
// scheme, and handed by a second copy to the one already running.

#include "test_framework.h"

#include "app/online_lobby.h"
#include "net/join_link.h"
#include "platform/discord_presence.h"

#include <atomic>
#include <chrono>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace gt3r;
namespace dc = gt3r::platform::discord;

TEST(join_link_text) {
    CHECK(net::join_link("gt3r", "abcd2345") == "gt3r://join/ABCD-2345");
    CHECK(net::join_link("gt4r", "ABCD-2345", "relay.example.org:7650") ==
          "gt4r://join/ABCD-2345?server=relay.example.org:7650");
    CHECK(net::join_link("gt3r", "nope").empty());
}

TEST(join_link_parse) {
    std::string server = "x", code;
    CHECK(net::parse_join_link("gt3r", "gt3r://join/ABCD-2345", server, code) && code == "ABCD2345" && server.empty());
    // As browsers and launchers pass it: any case, a trailing slash, escapes, the scheme without slashes.
    CHECK(net::parse_join_link("gt3r", "GT3R://Join/abcd-2345/", server, code) && code == "ABCD2345");
    CHECK(net::parse_join_link("gt3r", "gt3r:join/ABCD%2D2345", server, code) && code == "ABCD2345");
    CHECK(net::parse_join_link("gt3r", "gt3r://join/ABCD2345?server=relay.example.org%3A7650&x=1#top", server, code) &&
          code == "ABCD2345" && server == "relay.example.org:7650");
    CHECK(net::parse_join_link("gt3r", "gt3r://join/ABCD2345?server=[::1]:7650", server, code) && server == "[::1]:7650");
    // Not a link of this game, not a session code, or a server that is not a host name or address.
    CHECK(!net::parse_join_link("gt3r", "gt4r://join/ABCD2345", server, code));
    CHECK(!net::parse_join_link("gt3r", "gt3rx://join/ABCD2345", server, code));
    CHECK(!net::parse_join_link("gt3r", "gt3r://host/ABCD2345", server, code));
    CHECK(!net::parse_join_link("gt3r", "gt3r://join/ABCD0000", server, code)); // 0 is not in the alphabet
    CHECK(!net::parse_join_link("gt3r", "gt3r://join/", server, code));
    CHECK(!net::parse_join_link("gt3r", "gt3r://join/ABCD2345?server=a%20b", server, code));
    CHECK(!net::parse_join_link("gt3r", "gt3r://join/ABCD2345?server=a;rm", server, code));
    CHECK(!net::parse_join_link("gt3r", "gt3r://join/ABCD%2", server, code));
    CHECK(!net::parse_join_link("gt3r", "disc.iso", server, code));
    // The game's own scheme (GT3 Revisited's by default).
    CHECK(net::join_link_config().scheme == "gt3r" && net::is_join_link("gt3r://join/ABCD-2345"));
}

TEST(join_link_launch_session) {
    // A link among the arguments is read like --join <code>, with its server.
    std::vector<std::string> args = {"gt3r://join/abcd-2345?server=relay.example.org", "gt4r://join/ABCD2345"};
    LaunchSession s;
    size_t i = 0;
    CHECK(read_launch_session(args, i, s));
    CHECK(s.kind == LaunchSession::Kind::Join && s.code == "ABCD2345" && s.server == "relay.example.org" && s.link && i == 0);
    i = 1;
    CHECK(!read_launch_session(args, i, s)); // another game's
}

TEST(join_link_request) {
    const std::string req = net::join_link_request("gt3r", "gt3r://join/ABCD-2345");
    CHECK(req == "gt3r join-link\ngt3r://join/ABCD-2345");
    CHECK(net::join_link_in_request("gt3r", req) == "gt3r://join/ABCD-2345");
    CHECK(net::join_link_in_request("gt4r", req).empty() && net::join_link_in_request("gt3r", "gt3r join-link\n").empty());
}

TEST(join_link_hand_over) {
    // A second copy hands its link to the running one, which answers; with none running, nobody takes it.
    const net::JoinLinkConfig saved = net::join_link_config();
    std::random_device rd;
    net::JoinLinkConfig c = saved;
    c.port = u16(40000 + rd() % 20000);
    net::set_join_link_config(c);
    const auto start = std::chrono::steady_clock::now();
    CHECK(!net::hand_over_join_link("gt3r://join/ABCD-2345", 10000)); // (at once: the port is free)
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
    net::JoinLinkInbox inbox;
    if (!inbox.open()) { // the port is taken on this machine: nothing to check
        net::set_join_link_config(saved);
        return;
    }
    std::atomic<bool> done = false, taken = false;
    std::thread second([&] {
        taken = net::hand_over_join_link("gt3r://join/ABCD-2345");
        done = true;
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(700)); // (a copy busy loading answers late)
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(6);
    while (!done && std::chrono::steady_clock::now() < until) {
        inbox.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    second.join();
    CHECK(taken.load());
    CHECK(inbox.take().value_or("") == "gt3r://join/ABCD-2345" && !inbox.take());
    inbox.add("not a link");
    CHECK(!inbox.waiting());
    inbox.add("gt3r://join/ABCD-2345");
    CHECK(inbox.waiting());
    inbox.close();
    net::set_join_link_config(saved);
}

TEST(join_link_url_scheme_entry) {
    // Linux: the handler of the game's scheme, given the link as its argument (%u).
    CHECK(dc::url_desktop_entry("gt3r", "GT3 Revisited", "\"/opt/gt3r/gt3r\"") ==
          "[Desktop Entry]\nName=GT3 Revisited\nExec=\"/opt/gt3r/gt3r\" %u\nType=Application\nNoDisplay=true\n"
          "Categories=Game;\nMimeType=x-scheme-handler/gt3r;\n");
#if defined(_WIN32) || defined(__linux__)
    CHECK(!dc::register_url_scheme("gt3r; rm", "x")); // refused before anything is written
    CHECK(!dc::register_url_scheme("GT3R", "x"));
#endif
}
