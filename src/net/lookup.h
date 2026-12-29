#pragma once

// A name looked up without holding the caller: the system's lookup (net::resolve) returns only once a DNS server answered or
// the system gave up, which can take half a minute on a broken network.
//
//   net::Lookup l("relay.example.org", net::kDefaultRelayPort);
//   every frame: if (auto r = l.take()) ... r->address, or r->error when it is not valid

#include "net/socket.h"

#include <memory>
#include <optional>
#include <string>

namespace gt3r::net {

class Lookup {
public:
    struct Result {
        Address address;   // not valid(): the lookup failed
        std::string error; // why (resolve's text)
    };

    // Starts it, on a thread of its own. Nothing waits for that thread: a Lookup let go leaves it to end by itself.
    Lookup(const std::string& text, u16 default_port);
    std::optional<Result> take(); // the result, once (nullopt: still running, or taken)

private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace gt3r::net
