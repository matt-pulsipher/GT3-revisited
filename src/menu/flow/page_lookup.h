#pragma once

// First-match name lookups in a menu page's layers and items, for the flow's own pages.

#include "formats/menu/mbl.h"
#include "formats/menu/pmb.h"

#include <string_view>

namespace gt3r::menu::flow {

// The first layer named `name`, or nullptr.
inline const Layer* find_layer(const Page& p, std::string_view name) {
    for (const Layer& l : p.layers)
        if (l.name == name) return &l;
    return nullptr;
}

// The first element (not widget) named `name` in layer `l`, or nullptr (also for no layer).
inline const Element* find_element(const Layer* l, std::string_view name) {
    if (!l) return nullptr;
    for (const Element& e : l->elements)
        if (e.name == name) return &e;
    return nullptr;
}

// The first element or widget named `name`, layer by layer (each layer's elements before its widgets), or nullptr.
inline const Element* find_any(const Page& p, std::string_view name) {
    for (const Layer& l : p.layers) {
        for (const Element& e : l.elements)
            if (e.name == name) return &e;
        for (const Element& e : l.widgets)
            if (e.name == name) return &e;
    }
    return nullptr;
}

// The index of the first item named `name` in a page's flow, or -1 (also for no flow).
inline int item_index(const MblPage* flow, std::string_view name) {
    if (flow)
        for (size_t i = 0; i < flow->items.size(); ++i)
            if (flow->items[i].name == name) return int(i);
    return -1;
}

} // namespace gt3r::menu::flow
