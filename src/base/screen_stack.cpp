#include "base/screen_stack.h"

#if defined(__GNUC__) || defined(__clang__)
#include <cxxabi.h>
#endif
#include <cstdlib>

namespace gt3r {

std::string class_name(const std::type_info& t) {
    std::string name = t.name();
#if defined(__GNUC__) || defined(__clang__)
    int status = 0;
    if (char* d = abi::__cxa_demangle(t.name(), nullptr, nullptr, &status)) {
        if (status == 0) name = d;
        std::free(d);
    }
#endif
    // MSVC: "class gt3r::`anonymous namespace'::HubScreen".
    for (const char* prefix : {"class ", "struct "})
        if (name.rfind(prefix, 0) == 0) name.erase(0, std::char_traits<char>::length(prefix));
    // The last "::" outside a template's arguments.
    const size_t args = name.find('<');
    const size_t sep = name.rfind("::", args == std::string::npos ? std::string::npos : args);
    if (sep != std::string::npos) name.erase(0, sep + 2);
    return name;
}

namespace screen_stack_detail {

namespace {

std::string joined(const std::vector<std::string>& names) {
    std::string s;
    for (const std::string& n : names) s += (s.empty() ? "" : ", ") + n;
    return s;
}

} // namespace

void record(FlightRecorder& to, const std::vector<std::string>& popped, const std::vector<std::string>& pushed,
            const std::string* top, size_t depth) {
    if (!popped.empty() && !pushed.empty())
        to.record("screen", "replace %s -> %s [%zu]", joined(popped).c_str(), joined(pushed).c_str(), depth);
    else if (!pushed.empty())
        to.record("screen", "push %s [%zu]", joined(pushed).c_str(), depth);
    else if (top)
        to.record("screen", "pop %s -> %s [%zu]", joined(popped).c_str(), top->c_str(), depth);
    else
        to.record("screen", "pop %s [%zu]", joined(popped).c_str(), depth);
}

} // namespace screen_stack_detail

} // namespace gt3r
