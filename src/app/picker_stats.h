#pragma once

#include <string>
#include <utility>
#include <vector>

namespace gt3r {

// Stock figures in the same units as the preview. Zero means unpublished.
// Each game supplies the categories that make sense for its vehicles.
struct PickerStats {
    int power = 0, weight = 0, year = 0, cc = 0;
    std::string unit;
    using Fields = std::vector<std::pair<std::string, std::string>>;
    Fields categories, details;
    void category(std::string name, std::string value) {
        if (value.find_first_not_of("- ?") != std::string::npos)
            categories.emplace_back(std::move(name), std::move(value));
    }
};

// Owned by the editor so consecutive opponent slots share the same choices.
struct PickerFilter {
    enum class Order { Name, Power, Weight, Year, Displacement };
    Order order = Order::Name;
    bool descending = false;
    PickerStats::Fields selected;
    bool active() const { return !selected.empty() || order != Order::Name || descending; }
};

} // namespace gt3r
