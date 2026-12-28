#include "net/lookup.h"

#include <atomic>
#include <thread>
#include <utility>

namespace gt3r::net {

struct Lookup::State {
    Result result;
    std::atomic<bool> done{false}; // set after `result`, which the thread then leaves alone
};

Lookup::Lookup(const std::string& text, u16 default_port) : state_(std::make_shared<State>()) {
    std::thread([st = state_, text, default_port] { // (it touches nothing but its own copies and the shared state)
        Address a;
        if (resolve(text, default_port, a, &st->result.error)) st->result.address = a;
        st->done = true;
    }).detach();
}

std::optional<Lookup::Result> Lookup::take() {
    if (!state_ || !state_->done) return std::nullopt;
    return std::move(std::exchange(state_, nullptr)->result);
}

} // namespace gt3r::net
