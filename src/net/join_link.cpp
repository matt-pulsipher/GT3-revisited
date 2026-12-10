#include "net/join_link.h"

#include "net/rendezvous.h"

#include <cctype>
#include <chrono>
#include <optional>

namespace gt3r::net {

namespace {

JoinLinkConfig& config() {
    static JoinLinkConfig c;
    return c;
}

bool same_text(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(u8(a[i])) != std::tolower(u8(b[i]))) return false;
    return true;
}

int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// %XX decoded (browsers write ':' in a query as %3A); nullopt for a broken escape.
std::optional<std::string> percent_decode(std::string_view s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '%') {
            out += s[i];
            continue;
        }
        if (i + 2 >= s.size()) return std::nullopt;
        const int hi = hex_digit(s[i + 1]), lo = hex_digit(s[i + 2]);
        if (hi < 0 || lo < 0) return std::nullopt;
        out += char(hi * 16 + lo);
        i += 2;
    }
    return out;
}

// What a relay server's "host", "host:port" or "[v6]:port" can be made of.
bool server_text(const std::string& s) {
    if (s.empty() || s.size() > 255) return false;
    for (char c : s)
        if (!std::isalnum(u8(c)) && c != '.' && c != '-' && c != ':' && c != '[' && c != ']' && c != '_') return false;
    return true;
}

} // namespace

void set_join_link_config(JoinLinkConfig c) { config() = std::move(c); }
const JoinLinkConfig& join_link_config() { return config(); }

std::string join_link(std::string_view scheme, const std::string& code, const std::string& server) {
    const std::string c = normalize_code(code);
    if (!valid_code(c)) return {};
    std::string out = std::string(scheme) + "://join/" + format_code(c);
    if (!server.empty()) out += "?server=" + server;
    return out;
}

bool parse_join_link(std::string_view scheme, std::string_view link, std::string& server, std::string& code) {
    const size_t colon = link.find(':');
    if (colon == std::string_view::npos || !same_text(link.substr(0, colon), scheme)) return false;
    std::string_view rest = link.substr(colon + 1);
    while (!rest.empty() && rest.front() == '/') rest.remove_prefix(1);
    if (rest.size() < 5 || !same_text(rest.substr(0, 5), "join/")) return false;
    rest.remove_prefix(5);
    std::string_view query;
    if (const size_t q = rest.find('?'); q != std::string_view::npos) {
        query = rest.substr(q + 1);
        rest = rest.substr(0, q);
    }
    if (const size_t h = query.find('#'); h != std::string_view::npos) query = query.substr(0, h);
    if (const size_t h = rest.find('#'); h != std::string_view::npos) rest = rest.substr(0, h);
    while (!rest.empty() && rest.back() == '/') rest.remove_suffix(1);
    const std::optional<std::string> c = percent_decode(rest);
    if (!c) return false;
    const std::string n = normalize_code(*c);
    if (!valid_code(n)) return false;
    std::string s;
    while (!query.empty()) { // name=value&...: only server= means anything
        const size_t amp = query.find('&');
        const std::string_view pair = query.substr(0, amp);
        query = amp == std::string_view::npos ? std::string_view() : query.substr(amp + 1);
        const size_t eq = pair.find('=');
        if (eq == std::string_view::npos || !same_text(pair.substr(0, eq), "server")) continue;
        const std::optional<std::string> v = percent_decode(pair.substr(eq + 1));
        if (!v || !server_text(*v)) return false;
        s = *v;
    }
    code = n;
    server = s;
    return true;
}

bool parse_join_link(std::string_view link, std::string& server, std::string& code) {
    return parse_join_link(config().scheme, link, server, code);
}

bool is_join_link(std::string_view text) {
    std::string server, code;
    return parse_join_link(text, server, code);
}

std::string join_link_request(std::string_view scheme, std::string_view link) {
    return std::string(scheme) + " join-link\n" + std::string(link);
}

std::string join_link_in_request(std::string_view scheme, std::string_view request) {
    const std::string head = std::string(scheme) + " join-link\n";
    if (request.size() <= head.size() || request.substr(0, head.size()) != head || request.size() > 1024) return {};
    return std::string(request.substr(head.size()));
}

bool hand_over_join_link(const std::string& link, int wait_ms) {
    Address to;
    if (!resolve("127.0.0.1", config().port, to)) return false;
    {
        UdpSocket free; // the port is free: no copy is running, so this one starts at once
        if (free.open_local(config().port)) return false;
    }
    UdpSocket s;
    if (!s.open_local(0)) return false;
    const std::string req = join_link_request(config().scheme, link);
    if (!s.send_to(to, ByteSpan(reinterpret_cast<const u8*>(req.data()), req.size()))) return false;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(wait_ms);
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now());
        if (left.count() <= 0 || !s.wait_readable(int(left.count()))) return false;
        Address from;
        u8 buf[64];
        const size_t n = s.recv_from(from, buf, sizeof buf);
        if (n == 2 && buf[0] == 'O' && buf[1] == 'K' && from == to) return true;
    }
}

bool JoinLinkInbox::open(std::string* error) { return socket_.open_local(config().port, error); }

void JoinLinkInbox::close() { socket_.close(); }

void JoinLinkInbox::poll() {
    if (!socket_.is_open()) return;
    u8 buf[1100];
    Address from;
    while (const size_t n = socket_.recv_from(from, buf, sizeof buf)) {
        const std::string link =
            join_link_in_request(config().scheme, std::string_view(reinterpret_cast<const char*>(buf), n));
        if (!is_join_link(link)) continue;
        waiting_ = link;
        static const u8 ok[2] = {'O', 'K'};
        socket_.send_to(from, ByteSpan(ok, 2));
    }
}

void JoinLinkInbox::add(std::string link) {
    if (is_join_link(link)) waiting_ = std::move(link);
}

std::optional<std::string> JoinLinkInbox::take() {
    poll();
    std::optional<std::string> out = std::move(waiting_);
    waiting_.reset();
    return out;
}

JoinLinkInbox& join_links() {
    static JoinLinkInbox inbox;
    return inbox;
}

} // namespace gt3r::net
