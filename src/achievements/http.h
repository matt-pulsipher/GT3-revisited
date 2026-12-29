#pragma once

#include <functional>
#include <string>

namespace gt3r::ra {

// Only the rcheevos form API goes through this transport. Request and
// response bodies contain credentials and must never be logged or cached.
struct Request {
    std::string url, body, agent;
};
struct Response {
    int status = 0;
    std::string body;
};
using Transport = std::function<Response(const Request&)>;

constexpr size_t kMaxResponse = 32 * 1024 * 1024;
constexpr char kForm[] = "application/x-www-form-urlencoded";
Response post(const Request& request);

} // namespace gt3r::ra
