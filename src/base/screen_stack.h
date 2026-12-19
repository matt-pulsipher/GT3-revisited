#pragma once

// An app's screen stack changes, applied once a frame: the screens popped off the top, then the
// screens pushed, in order. Each change that does something is one recent event
// (base/flight_recorder.h), tag "screen", naming the screens by their class:
//   push HubScreen [2]
//   pop SettingsScreen -> HubScreen [1]
//   replace MenuScreen -> RaceScreen [2]
// The number is the stack's depth afterwards.

#include "base/flight_recorder.h"

#include <memory>
#include <string>
#include <typeinfo>
#include <vector>

namespace gt3r {

// A class's name without its namespaces ("gt3r::(anonymous namespace)::HubScreen" -> "HubScreen").
std::string class_name(const std::type_info& t);

namespace screen_stack_detail {
void record(FlightRecorder& to, const std::vector<std::string>& popped, const std::vector<std::string>& pushed,
            const std::string* top, size_t depth);
} // namespace screen_stack_detail

// Pops `pops` screens (never more than the stack holds), then pushes every screen of `pending`;
// `pops` ends at 0 and `pending` empty.
template <class S>
void apply_screen_changes(std::vector<std::unique_ptr<S>>& screens, std::vector<std::unique_ptr<S>>& pending, int& pops,
                          FlightRecorder& to = flight_recorder::global()) {
    std::vector<std::string> popped, pushed;
    for (; pops > 0 && !screens.empty(); --pops) {
        popped.push_back(class_name(typeid(*screens.back())));
        screens.pop_back();
    }
    pops = 0;
    for (auto& s : pending) {
        pushed.push_back(class_name(typeid(*s)));
        screens.push_back(std::move(s));
    }
    pending.clear();
    if (popped.empty() && pushed.empty()) return;
    std::string top;
    if (!screens.empty()) top = class_name(typeid(*screens.back()));
    screen_stack_detail::record(to, popped, pushed, screens.empty() ? nullptr : &top, screens.size());
}

// Destroys every screen from the top down: a screen may use what the one below it owns until it
// is gone (a race its menus'). std::vector::clear() leaves the order to the library, and MSVC's
// destroys the bottom one first.
template <class S>
void clear_screens(std::vector<std::unique_ptr<S>>& screens) {
    while (!screens.empty()) screens.pop_back();
}

} // namespace gt3r
