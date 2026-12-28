#include "platform/discord_presence.h"

#include "base/log.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <utility>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(_WIN32)
#define GT3R_DISCORD 1
#elif defined(__APPLE__) && !TARGET_OS_IPHONE
#define GT3R_DISCORD 1
#elif defined(__linux__) && !defined(__ANDROID__)
#define GT3R_DISCORD 1
#else
#define GT3R_DISCORD 0
#endif

#if GT3R_DISCORD
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#endif

namespace gt3r::platform {

namespace discord {

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char ch : s) {
        unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                out += buf;
            } else {
                out += ch;
            }
        }
    }
    return out;
}

std::string utf8_cut(std::string_view s, size_t max) {
    if (s.size() <= max) return std::string(s);
    size_t n = max;
    while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n; // s[n] continues a character
    return std::string(s.substr(0, n));
}

std::string handshake_json(std::string_view app_id) {
    return "{\"v\":1,\"client_id\":\"" + json_escape(app_id) + "\"}";
}

namespace {

constexpr size_t kMinText = 2, kMaxText = 128;

// ,"key":"value" when the value is long enough for Discord.
void text_field(std::string& out, bool& first, const char* key, const std::string& value) {
    std::string v = utf8_cut(value, kMaxText);
    if (v.size() < kMinText) return;
    if (!first) out += ',';
    first = false;
    out += '"';
    out += key;
    out += "\":\"";
    out += json_escape(v);
    out += '"';
}

} // namespace

std::string activity_json(const std::optional<DiscordActivity>& a, long long pid, unsigned nonce) {
    std::string out = "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(pid) + ",\"activity\":";
    if (!a) {
        out += "null";
    } else {
        out += '{';
        bool first = true;
        text_field(out, first, "details", a->details);
        text_field(out, first, "state", a->state);
        if (a->start > 0) {
            if (!first) out += ',';
            first = false;
            out += "\"timestamps\":{\"start\":" + std::to_string(a->start) + "}";
        }
        if (!a->large_image.empty()) {
            if (!first) out += ',';
            first = false;
            out += "\"assets\":{";
            bool f2 = true;
            text_field(out, f2, "large_image", a->large_image);
            text_field(out, f2, "large_text", a->large_text);
            out += '}';
        }
        if (a->party_size > 0 && a->party_max >= a->party_size) {
            if (!first) out += ',';
            first = false;
            const std::string id = a->party_id.empty() ? "gt3r-" + std::to_string(pid) : utf8_cut(a->party_id, kMaxText);
            out += "\"party\":{\"id\":\"" + json_escape(id) + "\",\"size\":[" + std::to_string(a->party_size) + "," +
                   std::to_string(a->party_max) + "]" + (a->public_party ? ",\"privacy\":1" : "") + "}";
            if (a->join_secret.size() >= kMinText && a->join_secret.size() <= kMaxText) {
                out += ",\"secrets\":{";
                bool f2 = true;
                text_field(out, f2, "join", a->join_secret);
                out += '}';
            }
        }
        if (!first) out += ',';
        out += "\"instance\":false}";
    }
    out += "},\"nonce\":\"" + std::to_string(nonce) + "\"}";
    return out;
}

std::vector<u8> frame(Op op, std::string_view json) {
    std::vector<u8> out(8 + json.size());
    u32 o = static_cast<u32>(op), n = static_cast<u32>(json.size());
    for (int i = 0; i < 4; ++i) {
        out[i] = static_cast<u8>(o >> (8 * i));
        out[4 + i] = static_cast<u8>(n >> (8 * i));
    }
    std::copy(json.begin(), json.end(), out.begin() + 8);
    return out;
}

long long frame_size(const u8* buf, size_t n) {
    if (n < 8) return 0;
    u32 len = u32(buf[4]) | u32(buf[5]) << 8 | u32(buf[6]) << 16 | u32(buf[7]) << 24;
    if (len > 64 * 1024) return -1;
    return n >= 8 + size_t(len) ? 8 + (long long)len : 0;
}

std::vector<std::string> socket_paths(const std::function<const char*(const char*)>& env) {
    std::vector<std::string> dirs;
    for (const char* var : {"XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP"}) {
        const char* v = env ? env(var) : nullptr;
        if (v && *v) dirs.emplace_back(v);
    }
    dirs.emplace_back("/tmp");
    std::vector<std::string> unique;
    for (std::string d : dirs) {
        while (d.size() > 1 && d.back() == '/') d.pop_back();
        if (std::find(unique.begin(), unique.end(), d) == unique.end()) unique.push_back(d);
    }
    // Discord's own folder first, then its Flatpak and Snap packages.
    static const char* const kSub[] = {"", "/app/com.discordapp.Discord", "/snap.discord"};
    std::vector<std::string> out;
    for (const char* sub : kSub)
        for (const std::string& d : unique)
            for (int i = 0; i < 10; ++i) out.push_back(d + sub + "/discord-ipc-" + std::to_string(i));
    return out;
}

namespace {

// The string value of the first "key" in a JSON object from `from` on (no unescaping beyond \"
// and \\; "" when it is not a string).
std::string string_value(std::string_view json, std::string_view key, size_t from = 0) {
    std::string pat = "\"" + std::string(key) + "\"";
    size_t at = json.find(pat, from);
    if (at == std::string_view::npos) return "";
    at = json.find(':', at + pat.size());
    if (at == std::string_view::npos) return "";
    for (++at; at < json.size() && (json[at] == ' ' || json[at] == '\t' || json[at] == '\n' || json[at] == '\r');) ++at;
    if (at >= json.size() || json[at] != '"') return "";
    std::string out;
    for (size_t i = at + 1; i < json.size(); ++i) {
        char c = json[i];
        if (c == '"') return out;
        if (c == '\\' && i + 1 < json.size()) c = json[++i];
        out += c;
    }
    return "";
}

} // namespace

bool is_ready(std::string_view json) { return string_value(json, "evt") == "READY"; }

std::string error_message(std::string_view json) { return string_value(json, "message"); }

std::string subscribe_json(std::string_view evt, unsigned nonce) {
    return "{\"cmd\":\"SUBSCRIBE\",\"evt\":\"" + json_escape(evt) + "\",\"args\":{},\"nonce\":\"" + std::to_string(nonce) +
           "\"}";
}

std::string event_name(std::string_view json) {
    // (a command's own answer names its event too: {"cmd":"SUBSCRIBE","data":{"evt":...},"evt":null})
    if (json.find("\"evt\":\"ERROR\"") != std::string_view::npos) return "ERROR";
    return string_value(json, "cmd") == "DISPATCH" ? string_value(json, "evt") : "";
}

std::string join_secret(std::string_view json) { return string_value(json, "secret"); }

std::string desktop_entry(std::string_view app_id, std::string_view command) {
    const std::string scheme = "discord-" + std::string(app_id);
    return "[Desktop Entry]\nName=Game " + std::string(app_id) + "\nExec=" + std::string(command) +
           "\nType=Application\nNoDisplay=true\nCategories=Discord;Games;\nMimeType=x-scheme-handler/" + scheme + ";\n";
}

std::string url_desktop_entry(std::string_view scheme, std::string_view name, std::string_view command) {
    return "[Desktop Entry]\nName=" + std::string(name) + "\nExec=" + std::string(command) +
           " %u\nType=Application\nNoDisplay=true\nCategories=Game;\nMimeType=x-scheme-handler/" + std::string(scheme) +
           ";\n";
}

#if GT3R_DISCORD
namespace {

// This executable's path ("" unknown).
std::string own_executable() {
#if defined(_WIN32)
    std::wstring w(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, w.data(), DWORD(w.size()));
        if (n == 0) return {};
        if (n < w.size()) {
            w.resize(n);
            break;
        }
        w.resize(w.size() * 2);
    }
    const int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(size_t(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), out.data(), len, nullptr, nullptr);
    return out;
#elif defined(__linux__)
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof buf);
    return n > 0 && size_t(n) < sizeof buf ? std::string(buf, size_t(n)) : std::string();
#else
    return {};
#endif
}

[[maybe_unused]] bool digits_only(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

#if defined(_WIN32)
std::wstring wide(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

bool set_value(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    const LONG r = RegSetValueExW(k, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                                  DWORD((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}
#endif

} // namespace
#endif

#if GT3R_DISCORD && defined(__linux__)
namespace {
// Writes `entry` as $XDG_DATA_HOME/applications/<file> (else ~/.local/share/applications), refreshes the folder's
// mimeinfo.cache and makes it the handler of x-scheme-handler/<scheme>.
bool install_handler(const std::string& file, const std::string& entry, const std::string& scheme) {
    std::string dir;
    if (const char* d = std::getenv("XDG_DATA_HOME"); d && *d) dir = d;
    else if (const char* h = std::getenv("HOME"); h && *h) dir = std::string(h) + "/.local/share";
    else return false;
    dir += "/applications";
    std::string mk = "mkdir -p '" + dir + "'";
    if (dir.find('\'') != std::string::npos || std::system(mk.c_str()) != 0) return false;
    std::FILE* f = std::fopen((dir + "/" + file).c_str(), "wb");
    if (!f) return false;
    const bool wrote = std::fwrite(entry.data(), 1, entry.size(), f) == entry.size();
    std::fclose(f);
    if (!wrote) return false;
    // The folder's mimeinfo.cache too (best effort): the desktop portal's "Open with" (sandboxed browsers, Flatpak and
    // Electron Discord clients) lists only the handlers registered there, whatever mimeapps.list's default says.
    const std::string cache = "update-desktop-database '" + dir + "' >/dev/null 2>&1";
    (void)std::system(cache.c_str());
    const std::string xdg = "xdg-mime default " + file + " x-scheme-handler/" + scheme + " >/dev/null 2>&1";
    return std::system(xdg.c_str()) == 0;
}
} // namespace
#endif

#if GT3R_DISCORD
namespace {
[[maybe_unused]] bool scheme_text(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.';
    });
}
} // namespace
#endif

std::string launch_command() {
#if GT3R_DISCORD && defined(__linux__)
    if (const char* appimage = std::getenv("APPIMAGE"); appimage && *appimage) return "\"" + std::string(appimage) + "\"";
    if (const char* flatpak = std::getenv("FLATPAK_ID"); flatpak && *flatpak) return "flatpak run " + std::string(flatpak);
#endif
#if GT3R_DISCORD
    const std::string exe = own_executable();
    return exe.empty() ? std::string() : "\"" + exe + "\"";
#else
    return {};
#endif
}

bool register_launch(std::string_view app_id) {
#if GT3R_DISCORD && defined(_WIN32)
    if (!digits_only(app_id)) return false;
    const std::string command = launch_command();
    if (command.empty()) return false;
    const std::wstring key = L"Software\\Classes\\discord-" + wide(std::string(app_id));
    const std::string exe = own_executable();
    return set_value(HKEY_CURRENT_USER, key, nullptr, L"URL:Run game " + wide(std::string(app_id)) + L" protocol") &&
           set_value(HKEY_CURRENT_USER, key, L"URL Protocol", L"") &&
           set_value(HKEY_CURRENT_USER, key + L"\\DefaultIcon", nullptr, wide(exe)) &&
           set_value(HKEY_CURRENT_USER, key + L"\\shell\\open\\command", nullptr, wide(command));
#elif GT3R_DISCORD && defined(__linux__)
    if (!digits_only(app_id)) return false;
    const std::string command = launch_command();
    if (command.empty()) return false;
    const std::string scheme = "discord-" + std::string(app_id);
    return install_handler(scheme + ".desktop", desktop_entry(app_id, command), scheme);
#else
    (void)app_id;
    return true; // macOS: the bundle's Info.plist declares the scheme
#endif
}

bool register_url_scheme(std::string_view scheme, std::string_view name) {
#if GT3R_DISCORD && defined(_WIN32)
    if (!scheme_text(scheme)) return false;
    const std::string command = launch_command();
    if (command.empty()) return false;
    const std::wstring key = L"Software\\Classes\\" + wide(std::string(scheme));
    return set_value(HKEY_CURRENT_USER, key, nullptr, L"URL:" + wide(std::string(name)) + L" join link") &&
           set_value(HKEY_CURRENT_USER, key, L"URL Protocol", L"") &&
           set_value(HKEY_CURRENT_USER, key + L"\\DefaultIcon", nullptr, wide(own_executable())) &&
           set_value(HKEY_CURRENT_USER, key + L"\\shell\\open\\command", nullptr, wide(command + " \"%1\""));
#elif GT3R_DISCORD && defined(__linux__)
    if (!scheme_text(scheme)) return false;
    const std::string command = launch_command();
    if (command.empty()) return false;
    return install_handler(std::string(scheme) + "-join.desktop", url_desktop_entry(scheme, name, command),
                           std::string(scheme));
#else
    (void)scheme, (void)name;
    return true; // macOS: the bundle's Info.plist declares the scheme
#endif
}

} // namespace discord

// --- the client ----------------------------------------------------------------------------

struct DiscordPresence::Shared {
    std::mutex mu;
    std::condition_variable cv;
    bool quit = false;
    bool dirty = false; // `want` not sent yet
    std::optional<DiscordActivity> want;
    std::optional<std::string> join;          // ACTIVITY_JOIN's secret, not taken yet
    bool connected = false;
    std::string status = "Starting";
    std::thread thread;
#if GT3R_DISCORD && !defined(_WIN32)
    int wake[2] = {-1, -1}; // a pipe: stop() writes to it, which ends the thread's wait on Discord's socket
    Shared() {
        if (::pipe(wake) != 0) wake[0] = wake[1] = -1; // (none: a wait lasts its time)
        for (int fd : wake)
            if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    ~Shared() {
        for (int fd : wake)
            if (fd >= 0) ::close(fd);
    }
#endif
};

#if GT3R_DISCORD

namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kRetry = std::chrono::seconds(15);
constexpr auto kMinInterval = std::chrono::seconds(5);

long long this_pid() {
#if defined(_WIN32)
    return (long long)GetCurrentProcessId();
#else
    return (long long)getpid();
#endif
}

// One connection to the Discord app.
class Pipe {
public:
    ~Pipe() { close(); }

    bool open() {
#if defined(_WIN32)
        for (int i = 0; i < 10; ++i) {
            std::string name = "\\\\.\\pipe\\discord-ipc-" + std::to_string(i);
            HANDLE h = CreateFileA(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                h_ = h;
                return true;
            }
        }
        return false;
#else
        for (const std::string& path : discord::socket_paths([](const char* v) { return std::getenv(v); })) {
            if (path.size() >= sizeof(sockaddr_un{}.sun_path)) continue;
            int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
            if (fd < 0) return false;
#if defined(__APPLE__)
            int one = 1;
            setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
            fcntl(fd, F_SETFD, FD_CLOEXEC);
            sockaddr_un addr{};
            addr.sun_family = AF_UNIX;
            std::copy(path.begin(), path.end(), addr.sun_path);
            if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) {
                fcntl(fd, F_SETFL, O_NONBLOCK); // write() and read() wait with poll
                fd_ = fd;
                return true;
            }
            ::close(fd);
        }
        return false;
#endif
    }

    void close() {
#if defined(_WIN32)
        if (h_ != INVALID_HANDLE_VALUE) CloseHandle(h_);
        h_ = INVALID_HANDLE_VALUE;
#else
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
#endif
        buf_.clear();
    }

    // The presence whose stop() ends a wait on Discord early (none: a wait lasts its time).
    DiscordPresence::Shared* stop = nullptr;

    // Sends a frame. A Discord app that has stopped reading is waited for until stop(), or 200 ms without `stop`
    // (Windows: until it reads).
    bool write(discord::Op op, std::string_view json) {
        std::vector<u8> f = discord::frame(op, json);
#if defined(_WIN32)
        DWORD done = 0;
        return WriteFile(h_, f.data(), DWORD(f.size()), &done, nullptr) && done == f.size();
#else
        size_t off = 0;
        while (off < f.size()) {
#if defined(MSG_NOSIGNAL)
            ssize_t n = ::send(fd_, f.data() + off, f.size() - off, MSG_NOSIGNAL);
#else
            ssize_t n = ::send(fd_, f.data() + off, f.size() - off, 0);
#endif
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) { // no room
                pollfd p[2] = {{fd_, POLLOUT, 0}, {stop ? stop->wake[0] : -1, POLLIN, 0}};
                if ((::poll(p, 2, stop ? -1 : 200) < 0 && errno == EINTR) || p[0].revents) continue;
                return false;
            }
            if (n <= 0) return false;
            off += size_t(n);
        }
        return true;
#endif
    }

    // Waits up to `ms` for a whole frame. 1: a frame in op/json; 0: none yet; -1: closed or broken.
    int read(int ms, discord::Op& op, std::string& json) {
        auto until = Clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            long long size = discord::frame_size(buf_.data(), buf_.size());
            if (size < 0) return -1;
            if (size > 0) {
                op = discord::Op(u32(buf_[0]) | u32(buf_[1]) << 8 | u32(buf_[2]) << 16 | u32(buf_[3]) << 24);
                json.assign(reinterpret_cast<const char*>(buf_.data()) + 8, size_t(size - 8));
                buf_.erase(buf_.begin(), buf_.begin() + size);
                return 1;
            }
            int left = int(std::chrono::duration_cast<std::chrono::milliseconds>(until - Clock::now()).count());
            if (left <= 0) return 0;
            u8 tmp[4096];
#if defined(_WIN32)
            DWORD avail = 0;
            if (!PeekNamedPipe(h_, nullptr, 0, nullptr, &avail, nullptr)) return -1;
            if (avail == 0) {
                const auto nap = std::chrono::milliseconds(std::min(left, 20));
                if (!stop) {
                    std::this_thread::sleep_for(nap);
                } else {
                    std::unique_lock<std::mutex> lock(stop->mu);
                    if (stop->cv.wait_for(lock, nap, [&] { return stop->quit; })) return 0;
                }
                continue;
            }
            DWORD got = 0;
            if (!ReadFile(h_, tmp, std::min<DWORD>(avail, sizeof tmp), &got, nullptr) || got == 0) return -1;
            buf_.insert(buf_.end(), tmp, tmp + got);
#else
            pollfd p[2] = {{fd_, POLLIN, 0}, {stop ? stop->wake[0] : -1, POLLIN, 0}}; // (-1: passed over)
            int r = ::poll(p, 2, left);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) return -1;
            if (p[0].revents == 0) return 0; // the time is up, or stop()
            ssize_t got = ::recv(fd_, tmp, sizeof tmp, 0);
            if (got < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            if (got <= 0) return -1;
            buf_.insert(buf_.end(), tmp, tmp + got);
#endif
        }
    }

private:
#if defined(_WIN32)
    HANDLE h_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
    std::vector<u8> buf_;
};

void set_status(DiscordPresence::Shared& s, bool connected, const char* text) {
    std::lock_guard<std::mutex> lock(s.mu);
    s.connected = connected;
    s.status = text;
}

void run(std::shared_ptr<DiscordPresence::Shared> s, std::string app_id, bool register_launch) {
    Pipe pipe;
    pipe.stop = s.get();
    bool connected = false;
    Clock::time_point next_try{}, last_send{};
    bool sent_any = false;
    unsigned nonce = 0;
    const long long pid = this_pid();
    bool logged_missing = false;
    if (register_launch && !discord::register_launch(app_id))
        LOG_WARN("Discord: could not register how Discord starts the game for a Join");

    auto hang_up = [&](const char* why) {
        pipe.close();
        connected = false;
        next_try = Clock::now() + kRetry;
        set_status(*s, false, why);
        std::lock_guard<std::mutex> lock(s->mu);
        s->dirty = true; // the next connection sends it again
    };

    for (;;) {
        {
            std::unique_lock<std::mutex> lock(s->mu);
            if (s->quit) break;
            if (!connected) s->cv.wait_until(lock, std::max(next_try, Clock::now()), [&] { return s->quit; });
            if (s->quit) break;
        }
        if (!connected) {
            if (!pipe.open()) {
                if (!logged_missing) LOG_INFO("Discord: no Discord app found; trying again every 15 s");
                logged_missing = true;
                next_try = Clock::now() + kRetry;
                set_status(*s, false, "Discord is not running");
                continue;
            }
            discord::Op op{};
            std::string json;
            int r = -1;
            if (pipe.write(discord::Op::Handshake, discord::handshake_json(app_id)))
                while ((r = pipe.read(3000, op, json)) == 1 && op == discord::Op::Ping) pipe.write(discord::Op::Pong, json);
            if (r != 1 || op != discord::Op::Frame || !discord::is_ready(json)) {
                std::string msg = r == 1 ? discord::error_message(json) : "";
                LOG_WARN("Discord: handshake refused%s%s", msg.empty() ? "" : ": ", msg.c_str());
                hang_up(msg.empty() ? "Discord did not answer" : "Discord refused the connection");
                continue;
            }
            LOG_INFO("Discord: connected");
            logged_missing = false;
            connected = true;
            sent_any = false;
            set_status(*s, true, "Connected");
            // Joining from Discord: the Join button and invites.
            if (!pipe.write(discord::Op::Frame, discord::subscribe_json("ACTIVITY_JOIN", ++nonce))) {
                hang_up("Disconnected");
                continue;
            }
        }

        // Send the latest activity when it changed and the rate allows.
        std::optional<std::optional<DiscordActivity>> send;
        {
            std::lock_guard<std::mutex> lock(s->mu);
            if (s->dirty && (!sent_any || Clock::now() - last_send >= kMinInterval)) {
                send = s->want;
                s->dirty = false;
            }
        }
        if (send) {
            if (!pipe.write(discord::Op::Frame, discord::activity_json(*send, pid, ++nonce))) {
                hang_up("Disconnected");
                continue;
            }
            last_send = Clock::now();
            sent_any = true;
        }

        discord::Op op{};
        std::string json;
        int r = pipe.read(250, op, json);
        if (r < 0) {
            LOG_INFO("Discord: disconnected");
            hang_up("Disconnected");
            continue;
        }
        if (r == 1) {
            if (op == discord::Op::Ping) {
                if (!pipe.write(discord::Op::Pong, json)) hang_up("Disconnected");
            } else if (op == discord::Op::Close) {
                LOG_INFO("Discord: closed (%s)", discord::error_message(json).c_str());
                hang_up("Disconnected");
            } else if (op == discord::Op::Frame) {
                const std::string evt = discord::event_name(json);
                if (evt == "ERROR") {
                    LOG_WARN("Discord: %s", discord::error_message(json).c_str());
                } else if (evt == "ACTIVITY_JOIN") {
                    if (std::string secret = discord::join_secret(json); !secret.empty()) {
                        LOG_INFO("Discord: joining from Discord");
                        std::lock_guard<std::mutex> lock(s->mu);
                        s->join = secret;
                    }
                }
            }
        }
    }

    if (connected) { // leave the profile as it was
        pipe.stop = nullptr;
        pipe.write(discord::Op::Frame, discord::activity_json(std::nullopt, pid, ++nonce));
        discord::Op op{};
        std::string json;
        pipe.read(200, op, json);
    }
}

} // namespace

bool DiscordPresence::supported() { return true; }

#else

bool DiscordPresence::supported() { return false; }

#endif

DiscordPresence::DiscordPresence() = default;

DiscordPresence::~DiscordPresence() { stop(); }

void DiscordPresence::start(const std::string& app_id, bool register_launch) {
    if (s_ && app_id == app_id_) return;
    stop();
#if GT3R_DISCORD
    if (app_id.empty()) return;
    app_id_ = app_id;
    s_ = std::make_shared<Shared>();
    s_->thread = std::thread(run, s_, app_id, register_launch);
#endif
}

void DiscordPresence::stop() {
    if (!s_) return;
    {
        std::lock_guard<std::mutex> lock(s_->mu);
        s_->quit = true;
    }
    s_->cv.notify_all();
#if GT3R_DISCORD && !defined(_WIN32)
    if (s_->wake[1] >= 0) (void)!::write(s_->wake[1], "", 1);
#endif
    if (s_->thread.joinable()) s_->thread.join();
    s_.reset();
    app_id_.clear();
}

bool DiscordPresence::running() const { return s_ != nullptr; }

void DiscordPresence::set(const std::optional<DiscordActivity>& a) {
    if (!s_) return;
    std::lock_guard<std::mutex> lock(s_->mu);
    if (s_->want == a) return;
    s_->want = a;
    s_->dirty = true;
}

std::optional<std::string> DiscordPresence::take_join() {
    if (!s_) return std::nullopt;
    std::lock_guard<std::mutex> lock(s_->mu);
    return std::exchange(s_->join, std::nullopt);
}

bool DiscordPresence::join_waiting() const {
    if (!s_) return false;
    std::lock_guard<std::mutex> lock(s_->mu);
    return s_->join.has_value();
}

bool DiscordPresence::connected() const {
    if (!s_) return false;
    std::lock_guard<std::mutex> lock(s_->mu);
    return s_->connected;
}

std::string DiscordPresence::status() const {
    if (!s_) return "Off";
    std::lock_guard<std::mutex> lock(s_->mu);
    return s_->status;
}

} // namespace gt3r::platform
