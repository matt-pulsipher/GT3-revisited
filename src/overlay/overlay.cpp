#include "overlay/overlay.h"
#include "overlay/sound_queue.h"

#include "base/app_identity.h"
#include "base/config.h"
#include "base/file.h"
#include "base/log.h"
#include "base/sha256.h"
#include "vfs/vfs.h"
#include "net/session.h"
#include "formats/png_reader.h"

#include <lua.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace gt3r::overlay {
namespace {

constexpr size_t kHeap = 2 * 1024 * 1024, kMaxSource = 64 * 1024;
constexpr size_t kMaxCommands = 256, kMaxExtensions = 8;
constexpr size_t kTextBytes = 1024;

// Check both the source of the frame and the live connection. A disconnected
// online race must never fall back to offline access. Menus stay offline only.
net::HudPolicy access(Hook hook, bool online) {
    const auto& session = net::online();
    if (online) return hook == Hook::Hud ? session.race_hud_policy() : net::HudPolicy::Off;
    return session.active() ? net::HudPolicy::Off : net::HudPolicy::Full;
}

// Count only time spent running this thread. A long frame, a suspended app or
// descheduling on a busy machine must not permanently stop a healthy overlay.
// Instruction and allocation limits are independent of clock availability.
u64 thread_cpu_ns() {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) {
        auto ns = [](FILETIME t) { return ((u64(t.dwHighDateTime) << 32) | t.dwLowDateTime) * 100; };
        return ns(kernel) + ns(user);
    }
#elif defined(CLOCK_THREAD_CPUTIME_ID)
    timespec t;
    if (!clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t)) return u64(t.tv_sec) * 1'000'000'000 + t.tv_nsec;
#endif
    return 0;
}

// The registry keys of a state's callbacks, and of the tables on_camera is given each time.
const char kMainCallback = 0, kCameraCallback = 0, kCameraTables = 0, kContactCallback = 0, kCarTable = 0, kCourseTable = 0;
enum CameraTable { kViewTable = 1, kAccelTable, kBoxTable, kWheelsTable, kWheelTable }; // (kWheelTable .. + 3)

// One picture as on_camera sees it: Camera plus what the host works out from it.
struct CameraFrame {
    const Camera* in = nullptr;
    bool cut = false;
    double dt = 0;
    float speed = 0, distance = 0;
    render::Vec3 accel; // right, up, forward
    std::array<float, 4> travel_speed{};
    bool box = false, behind = false;
    float left = 0, right = 0, bottom = 0, top = 0;
};

// Every allocation, including copying the frame into Lua, occurs inside a protected call.
// Lua errors can longjmp. Callbacks below keep only trivial objects across Lua API calls.
struct Vm {
    lua_State* state = nullptr;
    const Extension& mod;
    std::vector<Command>& commands;
    const Hud* hud = nullptr;
    const Graph* graph = nullptr;
    const CameraFrame* view = nullptr;
    Lens lens;
    std::span<const Contact> contacts;
    std::vector<Emission>* emissions = nullptr;
    const Contact* contact = nullptr;
    int remaining = 0;
    const GameBindings* bindings = nullptr;
    OfflineCall* pending = nullptr;
    OfflineCall* running = nullptr;
    const RaceFeed* feed = nullptr;
    std::shared_ptr<const CarSheet> car; // what the table at kCarTable was made from
    std::shared_ptr<const CourseSheet> course; // and the one at kCourseTable
    unsigned hidden = 0;
    Cut cut;
    bool save_results = false;
    const SoundQueue* sound_queue = nullptr; // on_hud of a game that plays sounds
    std::vector<std::vector<SoundRequest>> phrases;
    size_t asked = 0; // files in `phrases`
    bool stop_sounds = false, clear_pending = false;
    bool opponents_available = false;
    size_t used = 0, growth = 0, start = 0;
    int ticks = 0;
    u64 deadline = 0;
    size_t text_bytes = 0;

    Vm(const Extension& m, std::vector<Command>& out, const GameBindings* game) : mod(m), commands(out), bindings(game) {}
    ~Vm() { if (state) lua_close(state); }

    static void* alloc(void* data, void* ptr, size_t old, size_t size) {
        auto& vm = *static_cast<Vm*>(data);
        if (!ptr) old = 0; // on new allocations old is a Lua type tag
        if (!size) {
            vm.used -= old;
            std::free(ptr);
            return nullptr;
        }
        if (size > old && (size - old > kHeap - vm.used || size - old > vm.growth)) return nullptr;
        void* result = std::realloc(ptr, size);
        if (result) {
            vm.used = vm.used - old + size;
            if (size > old) vm.growth -= size - old;
        }
        return result;
    }

    static Vm& get(lua_State* l) {
        void* data;
        lua_getallocf(l, &data);
        return *static_cast<Vm*>(data);
    }
    static void limit(lua_State* l, lua_Debug*) {
        auto& vm = get(l);
        if (--vm.ticks <= 0) luaL_error(l, "overlay instruction limit exceeded");
        if (thread_cpu_ns() > vm.deadline) luaL_error(l, "overlay CPU limit exceeded");
    }

    static float number(lua_State* l, int arg, float lo = -8192, float hi = 8192) {
        const auto n = luaL_checknumber(l, arg);
        if (!std::isfinite(n) || n < lo || n > hi) luaL_argerror(l, arg, "number out of range");
        return float(n);
    }
    static u32 color(lua_State* l, int arg) {
        if (lua_isnoneornil(l, arg)) return 0xffffffff;
        if (lua_isinteger(l, arg)) {
            const auto n = lua_tointeger(l, arg);
            if (n >= 0 && n <= 0xffffffffLL) return u32(n);
        }
        size_t len;
        const char* s = luaL_checklstring(l, arg, &len);
        if ((len == 7 || len == 9) && *s == '#') {
            u32 v = 0;
            const auto [p, ec] = std::from_chars(s + 1, s + len, v, 16);
            if (ec == std::errc{} && p == s + len) return len == 7 ? (v << 8) | 255 : v;
        }
        return luaL_argerror(l, arg, "expected #RRGGBB, #RRGGBBAA or a packed RGBA integer");
    }

    static int draw(lua_State* l) {
        auto& vm = get(l);
        if (vm.commands.size() - vm.start >= kMaxCommands) return luaL_error(l, "too many draw commands");
        const auto kind = Command::Kind(lua_tointeger(l, lua_upvalueindex(1)));
        const int first = kind == Command::Sprite || kind == Command::Image ? 2 : 1;
        const float x = number(l, first), y = number(l, first + 1);
        float w = 0, h = 0, angle = 0;
        u32 rgba;
        size_t len = 0;
        const char* text = "";
        switch (kind) {
        case Command::Text:
            text = luaL_checklstring(l, 3, &len);
            if (len > 96 || std::memchr(text, 0, len)) return luaL_error(l, "invalid or long text");
            if ((vm.text_bytes += len) > kTextBytes) return luaL_error(l, "too much text");
            rgba = color(l, 4);
            h = lua_isnoneornil(l, 5) ? 12 : number(l, 5, 4, 64);
            if (vm.mod.broadcast && !lua_isnoneornil(l, 6)) {
                w = number(l, 6, 1, 4096);
                angle = lua_isnoneornil(l, 7) ? 0 : number(l, 7, 0, 1);
            }
            break;
        case Command::Circle:
            w = number(l, 3, 0, 2048);
            rgba = color(l, 4);
            break;
        case Command::Line:
            w = number(l, 3);
            h = number(l, 4);
            rgba = color(l, 5);
            angle = lua_isnoneornil(l, 6) ? 1 : number(l, 6, 0, 64);
            break;
        case Command::Rect:
            w = number(l, 3, 0);
            h = number(l, 4, 0);
            rgba = color(l, 5);
            break;
        case Command::Image:
            text = luaL_checklstring(l, 1, &len);
            if (!vm.mod.images.contains(std::string_view(text, len))) return luaL_argerror(l, 1, "unknown image");
            w = number(l, 4, 0, 2048);
            h = number(l, 5, 0, 2048);
            rgba = color(l, 6);
            break;
        case Command::Sprite:
            text = luaL_checklstring(l, 1, &len);
            if (std::string_view(text, len) != "vehicle" && std::string_view(text, len) != "gt4.tire_diagram_car")
                return luaL_error(l, "unknown sprite");
            w = number(l, 4, 0, 2048);
            h = number(l, 5, 0, 2048);
            angle = number(l, 6);
            rgba = color(l, 7);
            break;
        default: return luaL_error(l, "unknown command");
        }
        vm.commands.push_back({kind, x, y, w, h, angle, rgba, std::string(text, len), {}});
        if (kind == Command::Image) vm.commands.back().image = vm.mod.images.at(vm.commands.back().text);
        return 0;
    }

    static int anchor(lua_State* l) {
        auto& vm = get(l);
        if (!vm.hud) return luaL_error(l, "anchors are only available in on_hud");
        size_t len;
        const char* text = luaL_checklstring(l, 1, &len);
        const std::string_view name(text, len);
        constexpr std::string_view positions[] = {"top_left", "top_center", "top_right", "left", "center", "right",
                                                  "bottom_left", "bottom_center", "bottom_right"};
        if (std::find(std::begin(positions), std::end(positions), name) == std::end(positions))
            return luaL_argerror(l, 1, "unknown HUD anchor");
        const float x = name.ends_with("left") ? 0 : name.ends_with("right") ? 1 : .5f;
        const float y = name.starts_with("top") ? 0 : name.starts_with("bottom") ? 1 : .5f;
        const float dx = lua_isnoneornil(l, 2) ? 0 : number(l, 2);
        const float dy = lua_isnoneornil(l, 3) ? 0 : number(l, 3);
        lua_pushnumber(l, x * vm.hud->width + dx);
        lua_pushnumber(l, y * vm.hud->height + dy);
        return 2;
    }

    static void field(lua_State* l, const char* name, double value) {
        lua_pushnumber(l, value);
        lua_setfield(l, -2, name);
    }

    static void flag(lua_State* l, const char* name, bool value) {
        lua_pushboolean(l, value);
        lua_setfield(l, -2, name);
    }
    static void integer(lua_State* l, const char* name, int value) {
        lua_pushinteger(l, value);
        lua_setfield(l, -2, name);
    }
    static void string(lua_State* l, const char* name, std::string_view value) {
        if (value.empty()) return;
        size_t n = std::min<size_t>(value.size(), 96);
        while (n && n < value.size() && (u8(value[n]) & 0xc0) == 0x80) --n;
        lua_pushlstring(l, value.data(), n);
        lua_setfield(l, -2, name);
    }
    static void vector_field(lua_State* l, const char* key, render::Vec3 v) {
        lua_createtable(l, 0, 3);
        field(l, "x", v.x);
        field(l, "y", v.y);
        field(l, "z", v.z);
        lua_setfield(l, -2, key);
    }

    static render::Vec3 read_vector(lua_State* l, const char* key, render::Vec3 fallback, float bound) {
        lua_getfield(l, 2, key);
        if (!lua_isnil(l, -1)) {
            luaL_checktype(l, -1, LUA_TTABLE);
            auto component = [&](const char* name) {
                lua_getfield(l, -1, name);
                const float value = number(l, -1, -bound, bound);
                lua_pop(l, 1);
                return value;
            };
            fallback = {component("x"), component("y"), component("z")};
        }
        lua_pop(l, 1);
        return fallback;
    }

    static int emit(lua_State* l) {
        auto& vm = get(l);
        if (!vm.contact) return luaL_error(l, "effects.emit outside on_contact");
        size_t len;
        const char* kind = luaL_checklstring(l, 1, &len);
        if (std::string_view(kind, len) != "sparks") return luaL_error(l, "unknown particle effect");
        luaL_checktype(l, 2, LUA_TTABLE);
        Emission e;
        e.position = read_vector(l, "position", vm.contact->position, 1000000);
        e.velocity = read_vector(l, "velocity", vm.contact->velocity, 500);
        lua_getfield(l, 2, "count");
        const auto count = luaL_optnumber(l, -1, 1);
        if (!std::isfinite(count) || count < 0) return luaL_error(l, "invalid particle count");
        e.count = int(std::min<double>(vm.remaining, count));
        if (e.count) {
            vm.emissions->push_back(e);
            vm.remaining -= e.count;
        }
        return 0;
    }

    static void contact_frame(lua_State* l, const Contact& c) {
        lua_createtable(l, 0, 9);
        integer(l, "entry", c.entry);
        if (c.other) integer(l, "other", c.other);
        string(l, "kind", c.other ? "vehicle" : "scenery");
        vector_field(l, "position", c.position);
        vector_field(l, "normal", c.normal);
        vector_field(l, "velocity", c.velocity);
        field(l, "impulse", c.impulse);
        field(l, "sliding_speed", c.sliding_speed);
        flag(l, "held", c.held);
    }

    static void optional(lua_State* l, const char* name, double n) {
        if (n >= 0 && std::isfinite(n)) field(l, name, n);
    }
    static void session(lua_State* l, const Session& s) {
        lua_createtable(l, 0, 7);
        string(l, "kind", s.kind);
        if (s.targets[0] > 0 || s.targets[1] > 0 || s.targets[2] > 0) {
            lua_createtable(l, 0, 3);
            static constexpr const char* medals[] = {"gold", "silver", "bronze"};
            for (size_t i = 0; i < 3; ++i)
                if (s.targets[i] > 0) field(l, medals[i], s.targets[i]);
            lua_setfield(l, -2, "targets");
        }
        if (s.cones_total > 0) {
            integer(l, "cones_total", s.cones_total);
            if (s.cones >= 0) integer(l, "cones", s.cones);
        }
        if (s.sections > 0) integer(l, "sections", s.sections);
        flag(l, "wrong_way", s.wrong_way);
        if (s.penalty_left >= 0) integer(l, "penalty_left", s.penalty_left);
        lua_setfield(l, -2, "session");
    }
    static void race_data(lua_State* l, const RaceFeed& feed) {
        const Race& r = feed.race();
        session(l, r.session);
        string(l, "mode", r.mode == Mode::Replay ? "replay" : r.mode == Mode::Watch ? "watch" : "drive");
        string(l, "course", r.course);
        field(l, "elapsed", r.elapsed);
        field(l, "time_limit", r.time_limit);
        field(l, "track_length", r.length);
        integer(l, "total_laps", r.laps);
        integer(l, "focus", r.focus);
        flag(l, "started", r.started);
        flag(l, "complete", r.complete);
        flag(l, "position_final", r.position_final);
        flag(l, "can_direct", r.can_direct && get(l).mod.director);
        integer(l, "cameras", r.cameras);
        lua_createtable(l, int(r.standings.size()), 0);
        int i = 0;
        for (const Entry& e : r.standings) {
            lua_createtable(l, 0, 32);
            integer(l, "id", e.id);
            integer(l, "position", e.position);
            flag(l, "player", e.player);
            string(l, "label", e.label);
            string(l, "name", e.name);
            string(l, "class", e.category);
            string(l, "driver", e.driver);
            lua_createtable(l, int(e.shots.size()), 0);
            int j = 0;
            for (int shot : e.shots) {
                lua_pushinteger(l, shot);
                lua_rawseti(l, -2, ++j);
            }
            lua_setfield(l, -2, "shots");
            integer(l, "laps", e.laps);
            integer(l, "lap", e.laps + !e.finished);
            flag(l, "finished", e.finished);
            field(l, "speed", e.speed);
            field(l, "distance", e.distance);
            if (r.length > 0) field(l, "progress", e.distance / r.length - std::floor(e.distance / r.length));
            optional(l, "lap_time", e.lap_time);
            optional(l, "best_lap", e.best_lap);
            optional(l, "last_lap", e.last_lap);
            optional(l, "finish_time", e.finish_time);
            optional(l, "gap", e.gap);
            optional(l, "interval", e.interval);
            optional(l, "gap_m", e.gap_m);
            optional(l, "interval_m", e.interval_m);
            flag(l, "in_pits", e.pit);
            flag(l, "off_track", e.off_track);
            if (e.contact) string(l, "contact", e.contact == 2 ? "vehicle" : "scenery");
            integer(l, "stops", e.stops);
            integer(l, "required_stops", e.required_stops);
            integer(l, "penalty_s", e.penalty);
            integer(l, "ballast_kg", e.ballast);
            if (e.fuel) field(l, "fuel", *e.fuel);
            if (e.capacity) field(l, "capacity", *e.capacity);
            string(l, "tire_front", e.front);
            string(l, "tire_rear", e.rear);
            if (e.tires[0] >= 0) {
                lua_createtable(l, 4, 0);
                for (int w = 0; w < 4 && e.tires[w] >= 0; ++w) {
                    lua_pushnumber(l, e.tires[w]);
                    lua_rawseti(l, -2, w + 1);
                }
                lua_setfield(l, -2, "tires");
            }
            lua_rawseti(l, -2, ++i);
        }
        lua_setfield(l, -2, "standings");
        lua_createtable(l, int(feed.events().size()), 0);
        i = 0;
        for (const Event& e : feed.events()) {
            lua_createtable(l, 0, 7);
            string(l, "type", e.type);
            field(l, "time", e.time);
            if (e.id) integer(l, "id", e.id);
            if (e.other) integer(l, "other", e.other);
            if (e.lap) integer(l, "lap", e.lap);
            if (e.section) integer(l, "section", e.section);
            optional(l, "lap_time", e.lap_time);
            lua_rawseti(l, -2, ++i);
        }
        lua_setfield(l, -2, "events");
    }

    static int hide(lua_State* l) {
        auto& vm = get(l);
        if (!vm.hud) return luaL_error(l, "hide outside on_hud");
        size_t len;
        const char* key = luaL_checklstring(l, 1, &len);
        std::string_view layer(key, len);
        if (layer == "order") vm.hidden |= Order;
        else if (layer == "lap") vm.hidden |= Lap;
        else if (layer == "timing") vm.hidden |= Timing;
        else if (layer == "map") vm.hidden |= Map;
        else if (layer == "meters") vm.hidden |= Meters;
        else return luaL_argerror(l, 1, "unknown HUD layer");
        return 0;
    }
    static int cut_to(lua_State* l) {
        auto& vm = get(l);
        const auto id = luaL_checkinteger(l, 1);
        const auto camera = luaL_optinteger(l, 2, 0);
        bool ok = false;
        if (vm.hud && !vm.hud->online && vm.mod.director && vm.feed && vm.feed->race().can_direct) {
            const auto& r = vm.feed->race();
            if (camera >= 0 && camera <= r.cameras && std::any_of(r.standings.begin(), r.standings.end(),
                    [id, camera](const auto& e) {
                        return e.id == id && (!camera || std::find(e.shots.begin(), e.shots.end(), camera) != e.shots.end());
                    })) {
                vm.cut = {int(id), int(camera)};
                ok = true;
            }
        }
        lua_pushboolean(l, ok);
        return 1;
    }
    static int save(lua_State* l) {
        auto& vm = get(l);
        const bool ok = vm.hud && !vm.hud->online && vm.mod.results && vm.hud->mode != Mode::Replay;
        if (ok) vm.save_results = true;
        lua_pushboolean(l, ok);
        return 1;
    }
    static int play_fn(lua_State* l) {
        auto& vm = get(l);
        if (!vm.hud) return luaL_error(l, "sound.play outside on_hud");
        // One name, or a list of them: a phrase. All of it is checked before any of it is kept.
        const bool list = lua_istable(l, 1);
        const size_t count = list ? size_t(lua_rawlen(l, 1)) : 1;
        if (count < 1 || count > kMaxSoundsWaiting) return luaL_argerror(l, 1, "a phrase has 1 to 16 sounds");
        const double volume = luaL_optnumber(l, 2, 1);
        if (!(volume >= 0 && volume <= 1)) return luaL_argerror(l, 2, "volume out of range (0..1)");
        std::array<const std::string*, kMaxSoundsWaiting> files{};
        for (size_t i = 0; i < count; ++i) {
            if (list) lua_rawgeti(l, 1, lua_Integer(i + 1));
            else lua_pushvalue(l, 1);
            if (lua_type(l, -1) != LUA_TSTRING) return luaL_argerror(l, 1, "expected a sound name or a list of them");
            size_t len;
            const char* name = lua_tolstring(l, -1, &len);
            const auto it = vm.mod.sounds.find(std::string_view(name, len));
            if (it == vm.mod.sounds.end()) return luaL_argerror(l, 1, "unknown sound");
            files[i] = &it->second;
            lua_pop(l, 1);
        }
        bool room = vm.sound_queue && !vm.mod.muted;
        if (room) {
            const size_t free = vm.stop_sounds ? kMaxSoundsWaiting : vm.sound_queue->room(vm.mod.id, vm.clear_pending);
            room = vm.asked + count <= free;
        }
        if (room) {
            auto& phrase = vm.phrases.emplace_back();
            for (size_t i = 0; i < count; ++i) phrase.push_back({*files[i], float(volume)});
            vm.asked += count;
        }
        lua_pushboolean(l, room);
        return 1;
    }
    static int busy_fn(lua_State* l) {
        auto& vm = get(l);
        const bool queued = vm.sound_queue && !vm.mod.muted && !vm.stop_sounds && vm.sound_queue->busy(vm.mod.id, vm.clear_pending);
        lua_pushboolean(l, queued || vm.asked);
        return 1;
    }
    static int clear_fn(lua_State* l) {
        auto& vm = get(l);
        if (!vm.hud) return luaL_error(l, "sound.clear outside on_hud");
        vm.phrases.clear();
        vm.asked = 0;
        vm.clear_pending = true;
        return 0;
    }
    static int stop_fn(lua_State* l) {
        auto& vm = get(l);
        if (!vm.hud) return luaL_error(l, "sound.stop outside on_hud");
        vm.phrases.clear();
        vm.asked = 0;
        vm.stop_sounds = true;
        return 0;
    }

    static void vehicle(lua_State* l, const Vehicle& v) {
        lua_createtable(l, 0, 7);
        field(l, "width", v.width);
        field(l, "length", v.length);
        if (get(l).mod.broadcast && v.id) integer(l, "id", get(l).opponents_available ? v.id : 1);
    }
    // frame.car: made once for each sheet, as its curve is long and does not change during a race.
    static void car_table(lua_State* l, const CarSheet& c) {
        lua_createtable(l, 0, 10);
        field(l, "mass", c.mass);
        integer(l, "idle", c.idle);
        integer(l, "rev_limit", c.rev_limit);
        integer(l, "upshift", c.upshift);
        flag(l, "turbo", c.turbo);
        string(l, "gearbox", c.gearbox == Gearbox::Stepless ? "stepless" : c.gearbox == Gearbox::Single ? "single" : "stepped");
        field(l, "reverse", c.reverse);
        lua_createtable(l, int(c.torque.size()), 0);
        int i = 0;
        for (const auto& p : c.torque) {
            lua_createtable(l, 0, 2);
            field(l, "rpm", p.rpm);
            field(l, "torque", p.torque);
            lua_rawseti(l, -2, ++i);
        }
        lua_setfield(l, -2, "torque");
        lua_createtable(l, int(c.ratios.size()), 0);
        i = 0;
        for (const float r : c.ratios) {
            lua_pushnumber(l, r);
            lua_rawseti(l, -2, ++i);
        }
        lua_setfield(l, -2, "ratios");
    }
    static void car_data(lua_State* l, const Hud& h) {
        if (h.gauges) string(l, "gauges", h.gauges);
        if (!h.car) return;
        auto& vm = get(l);
        if (vm.car != h.car) {
            car_table(l, *h.car);
            lua_rawsetp(l, LUA_REGISTRYINDEX, &kCarTable);
            vm.car = h.car;
        }
        lua_rawgetp(l, LUA_REGISTRYINDEX, &kCarTable);
        lua_setfield(l, -2, "car");
        flag(l, "clutch_closed", h.clutch_closed);
        static constexpr const char* aids[] = {"off", "on", "active"};
        if (h.tcs >= 0 && h.tcs < 3) string(l, "tcs", aids[h.tcs]);
        if (h.asm_ >= 0 && h.asm_ < 3) string(l, "asm", aids[h.asm_]);
        if (h.suggested_gear > 0) integer(l, "suggested_gear", h.suggested_gear);
        if (h.boost) field(l, "boost", *h.boost);
        if (h.nitrous) field(l, "nitrous", *h.nitrous);
        if (h.lateral_g) field(l, "lateral_g", *h.lateral_g);
    }
    // frame.course_data: made once for each sheet, as the car's is.
    static void course_table(lua_State* l, const CourseSheet& c) {
        lua_createtable(l, 0, 8);
        flag(l, "loop", c.loop);
        optional(l, "start", c.start);
        optional(l, "finish", c.finish);
        int i = 0;
        if (!c.sectors.empty()) {
            lua_createtable(l, int(c.sectors.size()), 0);
            for (const float d : c.sectors) {
                lua_pushnumber(l, d);
                lua_rawseti(l, -2, ++i);
            }
            lua_setfield(l, -2, "sectors");
        }
        if (c.pit_entry >= 0 && c.pit_exit >= 0) {
            lua_createtable(l, 0, 2);
            field(l, "entry", c.pit_entry);
            field(l, "exit", c.pit_exit);
            lua_setfield(l, -2, "pit");
        }
        if (c.line.empty()) return;
        field(l, "line_start", c.line_start);
        field(l, "line_step", c.line_step);
        lua_createtable(l, int(c.line.size()), 0);
        i = 0;
        for (const auto& p : c.line) {
            lua_createtable(l, 0, 4);
            field(l, "x", p.x);
            field(l, "y", p.y);
            field(l, "z", p.z);
            field(l, "width", p.width);
            lua_rawseti(l, -2, ++i);
        }
        lua_setfield(l, -2, "line");
    }
    static void course_data(lua_State* l, const Hud& h) {
        if (!h.course) return;
        auto& vm = get(l);
        if (vm.course != h.course) {
            course_table(l, *h.course);
            lua_rawsetp(l, LUA_REGISTRYINDEX, &kCourseTable);
            vm.course = h.course;
        }
        lua_rawgetp(l, LUA_REGISTRYINDEX, &kCourseTable);
        lua_setfield(l, -2, "course_data");
    }
    static void frame(lua_State* l, const Hud& h) {
        lua_createtable(l, 0, 20);
        lua_pushboolean(l, h.online);
        lua_setfield(l, -2, "online");
        const bool opponents_available = get(l).opponents_available;
        lua_pushboolean(l, opponents_available);
        lua_setfield(l, -2, "opponents_available");
        field(l, "width", h.width);
        field(l, "height", h.height);
        field(l, "time", h.time);
        field(l, "speed", h.speed);
        field(l, "rpm", h.rpm);
        field(l, "redline", h.redline);
        field(l, "gear", h.gear);
        field(l, "throttle", h.throttle);
        field(l, "brake", h.brake);
        field(l, "lap", h.lap);
        field(l, "position", h.position);
        if (h.progress >= 0) field(l, "progress", h.progress);
        if (h.lap_time >= 0) field(l, "lap_time", h.lap_time);
        if (h.best_lap >= 0) field(l, "best_lap", h.best_lap);
        lua_pushboolean(l, h.onboard);
        lua_setfield(l, -2, "onboard");
        const auto& p = h.player;
        vehicle(l, p);
        lua_setfield(l, -2, "player");
        // Never expose even the opponent count under the player-only rule.
        const auto opponents = opponents_available ? std::span<const Vehicle>(h.opponents) : std::span<const Vehicle>{};
        lua_createtable(l, int(opponents.size()), 0);
        int i = 0;
        for (const auto& v : opponents) {
            vehicle(l, v);
            const float x = v.x - p.x, z = v.z - p.z;
            field(l, "right", x * p.right_x + z * p.right_z);
            field(l, "forward", x * p.forward_x + z * p.forward_z);
            field(l, "distance", std::hypot(x, z));
            field(l, "relative_heading", std::atan2(v.forward_x * p.right_x + v.forward_z * p.right_z,
                                                    v.forward_x * p.forward_x + v.forward_z * p.forward_z));
            lua_rawseti(l, -2, ++i);
        }
        lua_setfield(l, -2, "opponents");
        if (get(l).feed) race_data(l, *get(l).feed);
        if (get(l).mod.broadcast) car_data(l, h), course_data(l, h);
    }
    static void curve(lua_State* l, const Graph& g) {
        lua_createtable(l, 0, 7);
        lua_pushstring(l, g.power ? "power" : "torque");
        lua_setfield(l, -2, "kind");
        field(l, "width", g.width);
        field(l, "height", g.height);
        field(l, "min_rpm", g.min_rpm);
        field(l, "max_rpm", g.max_rpm);
        lua_pushinteger(l, g.color);
        lua_setfield(l, -2, "color");
        lua_createtable(l, int(g.points.size()), 0);
        int i = 0;
        for (const auto& p : g.points) {
            lua_createtable(l, 0, 2);
            field(l, "x", p.x);
            field(l, "y", p.y);
            lua_rawseti(l, -2, ++i);
        }
        lua_setfield(l, -2, "points");
    }

    // on_camera gets the same tables every picture (made in init), so a picture allocates nothing.
    static void camera_table(lua_State* l, int which) {
        lua_rawgetp(l, LUA_REGISTRYINDEX, &kCameraTables);
        lua_rawgeti(l, -1, which);
        lua_remove(l, -2);
    }
    static void camera_frame(lua_State* l, const CameraFrame& c) {
        const Camera& in = *c.in;
        camera_table(l, kViewTable);
        lua_pushlstring(l, in.view.data(), std::min<size_t>(in.view.size(), 32));
        lua_setfield(l, -2, "view");
        lua_pushstring(l, in.mode == Mode::Replay ? "replay" : in.mode == Mode::Watch ? "watch" : "drive");
        lua_setfield(l, -2, "mode");
        flag(l, "cut", c.cut);
        field(l, "time", in.time);
        field(l, "dt", c.dt);
        field(l, "fov", in.fov * 180 / 3.14159265358979);
        field(l, "zoom", in.zoom);
        integer(l, "focus", in.focus);
        field(l, "speed", c.speed);
        field(l, "distance", c.distance);
        camera_table(l, kAccelTable);
        field(l, "forward", c.accel.z);
        field(l, "right", c.accel.x);
        field(l, "up", c.accel.y);
        lua_setfield(l, -2, "accel");
        flag(l, "behind", c.behind);
        if (c.box) {
            camera_table(l, kBoxTable);
            field(l, "left", c.left);
            field(l, "right", c.right);
            field(l, "bottom", c.bottom);
            field(l, "top", c.top);
        } else {
            lua_pushnil(l);
        }
        lua_setfield(l, -2, "box");
        if (in.has_wheels) {
            camera_table(l, kWheelsTable);
            for (int i = 0; i < 4; ++i) {
                camera_table(l, kWheelTable + i);
                field(l, "travel", in.wheels[size_t(i)].travel);
                field(l, "speed", c.travel_speed[size_t(i)]);
                flag(l, "ground", in.wheels[size_t(i)].ground);
                lua_rawseti(l, -2, i + 1);
            }
        } else {
            lua_pushnil(l);
        }
        lua_setfield(l, -2, "wheels");
    }
    static float lens_field(lua_State* l, const char* name, float none, float lo, float hi) {
        lua_getfield(l, -1, name);
        float v = none;
        if (!lua_isnil(l, -1)) {
            if (lua_type(l, -1) != LUA_TNUMBER) luaL_error(l, "on_camera: %s must be a number", name);
            const double n = lua_tonumber(l, -1);
            if (!std::isfinite(n)) luaL_error(l, "on_camera: %s must be finite", name);
            v = float(std::clamp(n, double(lo), double(hi)));
        }
        lua_pop(l, 1);
        return v;
    }

    static int init(lua_State* l) {
        const auto& mod = get(l).mod;
        // Copy an allowlist into a fresh environment. No loaders, protected calls (which
        // could swallow the count hook), finalizers, metatables or access to the host.
        luaopen_base(l);
        lua_newtable(l);
        for (const auto* key : {"assert", "error", "ipairs", "next", "pairs", "select", "tonumber", "tostring", "type"}) {
            lua_getfield(l, -2, key);
            lua_setfield(l, -2, key);
        }
        lua_rawseti(l, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
        lua_pop(l, 1);
        luaopen_math(l);
        lua_setglobal(l, "math");
        lua_newtable(l);
        lua_pushcfunction(l, anchor);
        lua_setfield(l, -2, "anchor");
        if (mod.broadcast) {
            lua_pushcfunction(l, hide);
            lua_setfield(l, -2, "hide");
            lua_pushcfunction(l, cut_to);
            lua_setfield(l, -2, "cut");
            lua_pushcfunction(l, save);
            lua_setfield(l, -2, "save_results");
        }
        lua_setglobal(l, "hud");
        if (!mod.sounds.empty()) {
            lua_newtable(l);
            lua_pushcfunction(l, play_fn);
            lua_setfield(l, -2, "play");
            lua_pushcfunction(l, busy_fn);
            lua_setfield(l, -2, "busy");
            lua_pushcfunction(l, clear_fn);
            lua_setfield(l, -2, "clear");
            lua_pushcfunction(l, stop_fn);
            lua_setfield(l, -2, "stop");
            lua_setglobal(l, "sound");
        }
        if (mod.effects) {
            lua_newtable(l);
            lua_pushcfunction(l, emit);
            lua_setfield(l, -2, "emit");
            lua_setglobal(l, "effects");
        }
        lua_newtable(l);
        const char* names[] = {"line", "rect", "circle", "text", "sprite", "image"};
        for (int i = 0; i < (mod.broadcast ? 6 : 5); ++i) {
            lua_pushinteger(l, i);
            lua_pushcclosure(l, draw, 1);
            lua_setfield(l, -2, names[i]);
        }
        lua_setglobal(l, "draw");
        lua_newtable(l);
        for (const auto& s : mod.settings) {
            // Only validated, declared values cross the sandbox boundary. Keep
            // integral values as Lua integers for existing HUDs (including text).
            if (s.kind == ModSetting::Kind::Toggle)
                lua_pushboolean(l, s.value == "on");
            else if (s.kind == ModSetting::Kind::Choice)
                lua_pushlstring(l, s.value.data(), s.value.size());
            else {
                const double number = std::strtod(s.value.c_str(), nullptr);
                if (std::trunc(number) == number) lua_pushinteger(l, lua_Integer(number));
                else lua_pushnumber(l, number);
            }
            lua_setfield(l, -2, s.name.c_str());
        }
        lua_setglobal(l, "settings");
        lua_pushstring(l, app_identity().file_stem.c_str());
        lua_setglobal(l, "game");
        lua_pushstring(l, mod.language.c_str());
        lua_setglobal(l, "language");
        if (luaL_loadbufferx(l, reinterpret_cast<const char*>(mod.source.data()), mod.source.size(), "@overlay", "t") != LUA_OK)
            return lua_error(l);
        lua_call(l, 0, 0);
        // Camera, effects and GT Auto mods may also draw with on_hud.
        const char* callback = mod.hook == Hook::Hud ? "on_hud" : "on_engine_curve";
        lua_getglobal(l, callback);
        if (!lua_isfunction(l, -1) && !mod.camera && !mod.effects && !mod.gtauto)
            return luaL_error(l, "expected function %s", callback);
        lua_rawsetp(l, LUA_REGISTRYINDEX, &kMainCallback);
        if (get(l).bindings) get(l).bindings->bind(l, mod);
        if (mod.effects) {
            lua_getglobal(l, "on_contact");
            if (!lua_isfunction(l, -1)) return luaL_error(l, "expected function on_contact");
            lua_rawsetp(l, LUA_REGISTRYINDEX, &kContactCallback);
        }
        if (mod.camera) {
            lua_getglobal(l, "on_camera");
            if (!lua_isfunction(l, -1)) return luaL_error(l, "expected function on_camera");
            lua_rawsetp(l, LUA_REGISTRYINDEX, &kCameraCallback);
            lua_createtable(l, kWheelTable + 3, 0);
            const int sizes[] = {20, 3, 4, 4};
            for (int i = kViewTable; i < kWheelTable + 4; ++i) {
                lua_createtable(l, i == kWheelsTable ? 4 : 0, i < kWheelTable ? sizes[i - kViewTable] : 3);
                lua_rawseti(l, -2, i);
            }
            lua_rawsetp(l, LUA_REGISTRYINDEX, &kCameraTables);
        }
        return 0;
    }

    static int invoke(lua_State* l) {
        auto& vm = get(l);
        if (vm.pending) {
            vm.running = vm.pending;
            return vm.running->invoke(l, vm.mod);
        }
        if (!vm.contacts.empty()) {
            for (const Contact& c : vm.contacts) {
                lua_rawgetp(l, LUA_REGISTRYINDEX, &kContactCallback);
                contact_frame(l, c);
                vm.contact = &c;
                lua_call(l, 1, 0);
                vm.contact = nullptr;
            }
            return 0;
        }
        if (vm.view) {
            lua_rawgetp(l, LUA_REGISTRYINDEX, &kCameraCallback);
            camera_frame(l, *vm.view);
            lua_call(l, 1, 1);
            if (lua_isnil(l, -1)) return 0;
            if (!lua_istable(l, -1)) return luaL_error(l, "on_camera must return a table or nil");
            vm.lens.widen = lens_field(l, "widen", 1, kMinWiden, kMaxWiden);
            vm.lens.right = lens_field(l, "right", 0, -kMaxEyeOffset, kMaxEyeOffset);
            vm.lens.up = lens_field(l, "up", 0, -kMaxEyeOffset, kMaxEyeOffset);
            vm.lens.back = lens_field(l, "back", 0, -kMaxEyeOffset, kMaxEyeOffset);
            return 0;
        }
        lua_rawgetp(l, LUA_REGISTRYINDEX, &kMainCallback);
        if (lua_isnil(l, -1)) return 0; // (a camera mod without on_hud)
        if (vm.hud) frame(l, *vm.hud);
        else curve(l, *vm.graph);
        lua_call(l, 1, 0);
        return 0;
    }

    std::string call(const CameraFrame& c) {
        view = &c;
        lens = {};
        auto why = call(nullptr, nullptr);
        view = nullptr;
        return why;
    }

    std::string call(const Hud* h, const Graph* g) {
        start = commands.size();
        cut = {};
        hidden = 0;
        phrases.clear();
        asked = 0;
        stop_sounds = clear_pending = false;
        save_results = false;
        if (!state) {
            growth = 2 * kHeap;
            state = lua_newstate(alloc, this, luaL_makeseed(nullptr));
            if (!state) return "Could not allocate a Lua state.";
            if (auto why = protected_call(init); !why.empty()) return why;
            commands.resize(start); // never draw during module initialization
        }
        hud = h;
        graph = g;
        growth = kHeap / 2;
        auto why = protected_call(invoke);
        hud = nullptr;
        graph = nullptr;
        return why;
    }

    std::string protected_call(lua_CFunction f) {
        ticks = 100;
        text_bytes = 0;
        deadline = thread_cpu_ns() + 20'000'000; // 20 ms, above a coarse Windows clock tick
        lua_sethook(state, limit, LUA_MASKCOUNT, 1000);
        lua_pushcfunction(state, f);
        if (lua_pcall(state, 0, 0, 0) == LUA_OK) return {};
        if (lua_type(state, -1) != LUA_TSTRING) return "Lua callback failed.";
        size_t n;
        const char* error = lua_tolstring(state, -1, &n);
        std::string why(error, std::min<size_t>(n, 160));
        for (char& c : why) if (u8(c) < 32) c = ' ';
        return why.empty() ? "Lua callback failed." : why;
    }
};

std::string section_for(const std::string& disc, const std::string& id) {
    // A folder name can contain characters with special meaning in an INI section.
    std::string section = "overlay." + disc + ".";
    constexpr char hex[] = "0123456789abcdef";
    for (unsigned char c : id) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') section += char(c);
        else section += '%', section += hex[c >> 4], section += hex[c & 15];
    }
    return section;
}

} // namespace

struct Host::Instance : Extension {
    std::unique_ptr<Vm> vm;
    bool stopped = false;
};

OfflineCall* current_call(lua_State* l) { return Vm::get(l).running; }

Host::Host(const GameBindings* bindings) : bindings_(bindings) {}
Host::~Host() = default;

void Host::set_language(std::string_view code) {
    // (GT3's codes and GT4's; both games' other English ones are US, GB, UK and BR)
    static constexpr std::pair<std::string_view, const char*> kCodes[] = {
        {"JP", "ja"}, {"FR", "fr"}, {"GR", "de"}, {"DE", "de"}, {"IT", "it"}, {"SP", "es"},
        {"ES", "es"}, {"PT", "pt"}, {"KR", "ko"}, {"CN", "zh"}, {"TW", "zh"}};
    const auto it = std::find_if(std::begin(kCodes), std::end(kCodes), [&](const auto& c) { return c.first == code; });
    const std::string_view language = it == std::end(kCodes) ? "en" : it->second;
    if (language == language_) return;
    language_ = language;
    for (auto& m : mods_) {
        m->language = language_;
        m->vm.reset();
    }
}

void Host::reload(const Vfs* vfs, const IniDocument& config, std::string_view disc) {
    // Opening the Mods page rescans the directory. Preserve each unchanged instance,
    // including any failure the player came to inspect, until it is turned off or edited.
    std::vector<std::unique_ptr<Instance>> previous;
    previous.swap(mods_);
    if (!vfs) return;
    std::erase_if(previous, [](const auto& m) { return !m->vm && !m->stopped; });
    const auto key = disc.empty() ? vfs->disc_key() : std::string(disc);
    size_t active = 0;
    const auto& installed = vfs->mods();
    for (auto it = installed.rbegin(); it != installed.rend(); ++it) {
        const auto& m = *it; // highest priority gets the first slot
        if (!m.overlay || !m.for_disc) continue;
        auto& e = *mods_.emplace_back(std::make_unique<Instance>());
        e.id = m.id;
        e.hook = m.overlay->hook;
        e.broadcast = m.overlay->broadcast;
        static_cast<Permissions&>(e) = *m.overlay;
        e.after_finish = m.overlay->after_finish;
        e.error = m.overlay->error;
        if (!bindings_ && e.gtauto) e.error = "This game does not support the requested menu hooks.";
        if (!e.error.empty()) continue;
        const auto file = File::open(m.root + "/" + m.overlay->script);
        if (!file || !file->size() || file->size() > kMaxSource) {
            e.error = "Missing or empty script, or over 64 KiB.";
            continue;
        }
        try {
            e.source = file->read_at(0, size_t(file->size()));
        } catch (const FormatError&) {
            e.error = "Could not read overlay script.";
            continue;
        }
        e.digest = sha256_hex(e.source);
        // An API 1 approval can never turn into a camera or file permission through
        // an edit to mod.ini. Reskinning a PNG doesn't change the executable permissions.
        if (e.broadcast) {
            // Every permission is in the key, so an approval never carries over to one that was not there. The first two
            // have places of their own, as the approvals already given do.
            std::string key = std::string("hud2:") + (e.director ? "1" : "0") + (e.results ? "1:" : "0:");
            for (const Permission& p : permission_list())
                if (e.*p.on && p.on != &Permissions::director && p.on != &Permissions::results) key += std::string(p.key) + ":";
            key += e.digest;
            e.digest = sha256_hex({reinterpret_cast<const u8*>(key.data()), key.size()});
        }
        e.section = section_for(key, m.id);
        e.approved = config.get(e.section, "approved") == e.digest;
        e.settings = m.overlay->settings;
        e.language = language_;
        e.muted = config.get(e.section, "muted") == "on";
        for (const auto& [name, sound] : m.overlay->sounds) e.sounds.emplace(name, m.root + "/" + sound);
        if (e.approved && m.enabled) {
            if (active++ >= kMaxExtensions) e.error = "Too many overlays enabled (maximum 8).";
            else {
                size_t pixels = 1024 * 1024;
                for (const auto& [name, image] : m.overlay->images) {
                    const auto png = File::open(m.root + "/" + image);
                    if (!png || !png->size() || png->size() > 4 * 1024 * 1024) {
                        e.error = "Missing or oversized overlay image: " + image;
                        break;
                    }
                    try {
                        auto decoded = std::make_shared<PngImage>(decode_png(png->read_at(0, size_t(png->size())), 1024, pixels));
                        pixels -= decoded->rgba.size();
                        e.images.emplace(name, std::move(decoded));
                    } catch (const FormatError&) {
                        e.error = "Invalid or oversized overlay image: " + image;
                        break;
                    }
                }
                if (!e.error.empty()) {
                    e.images.clear();
                    continue;
                }
                e.active = true;
                for (auto& old : previous) {
                    if (old && old->section == e.section && old->digest == e.digest && old->hook == e.hook && old->settings == e.settings &&
                        old->sounds.empty() == e.sounds.empty()) {
                        old->images = std::move(e.images);
                        old->sounds = std::move(e.sounds);
                        old->muted = e.muted;
                        old->after_finish = e.after_finish;
                        mods_.back() = std::move(old);
                        break;
                    }
                }
                continue;
            }
        }
        Bytes{}.swap(e.source);
    }
    std::reverse(mods_.begin(), mods_.end()); // draw the highest priority last
}

const Extension* Host::find(std::string_view id) const {
    for (const auto& m : mods_)
        if (m->id == id) return m.get();
    return nullptr;
}

bool Host::active(Hook hook, bool online) const {
    for (const auto& m : mods_)
        if (m->hook == hook && m->active) return access(hook, online) != net::HudPolicy::Off;
    return false;
}

bool Host::broadcast(bool online) const {
    for (const auto& m : mods_)
        if (m->broadcast && m->active) return access(Hook::Hud, online) != net::HudPolicy::Off;
    return false;
}

bool Host::director() const {
    return access(Hook::Hud, false) == net::HudPolicy::Full &&
           std::any_of(mods_.begin(), mods_.end(), [](const auto& m) { return m->director && m->active; });
}

bool Host::camera_active() const {
    return access(Hook::Hud, false) == net::HudPolicy::Full &&
           std::any_of(mods_.begin(), mods_.end(), [](const auto& m) { return m->camera && m->active; });
}

bool Host::effects_active() const {
    return access(Hook::Hud, false) == net::HudPolicy::Full &&
           std::any_of(mods_.begin(), mods_.end(), [](const auto& m) { return m->effects && m->active; });
}

bool Host::offline_active(bool Permissions::*permission) const {
    return bindings_ && access(Hook::Hud, false) == net::HudPolicy::Full &&
           std::any_of(mods_.begin(), mods_.end(), [permission](const auto& m) { return (*m).*permission && m->active; });
}

void Host::run_offline(bool Permissions::*permission, OfflineCall& call, std::string_view only) {
    if (!offline_active(permission)) return;
    for (auto& e : mods_) {
        if (!((*e).*permission) || !e->active || (!only.empty() && e->id != only)) continue;
        if (!e->vm) e->vm = std::make_unique<Vm>(*e, commands_, bindings_);
        const auto start = commands_.size();
        Vm& vm = *e->vm;
        vm.feed = nullptr;
        vm.pending = &call;
        e->error = vm.call(nullptr, nullptr);
        vm.pending = vm.running = nullptr;
        commands_.resize(start);
        call.finish(e->error.empty());
        if (!e->error.empty()) {
            e->active = false;
            e->stopped = true;
            e->vm.reset();
            LOG_WARN("Overlay %s stopped: %s", e->id.c_str(), e->error.c_str());
        }
    }
}

std::shared_ptr<const PngImage> Host::find_image(std::string_view mod, std::string_view name) const {
    for (const auto& e : mods_)
        if (e->id == mod)
            if (const auto it = e->images.find(name); it != e->images.end()) return it->second;
    return nullptr;
}

std::span<const Emission> Host::contacts(std::span<const Contact> step) {
    emissions_.clear();
    if (step.empty() || !effects_active()) return {};
    for (auto& e : mods_) {
        if (!e->effects || !e->active) continue;
        if (!e->vm) e->vm = std::make_unique<Vm>(*e, commands_, bindings_);
        const auto start = commands_.size(), before = emissions_.size();
        Vm& vm = *e->vm;
        vm.feed = nullptr;
        vm.contacts = step.first(std::min<size_t>(step.size(), 64));
        vm.emissions = &emissions_;
        vm.remaining = 32;
        e->error = vm.call(nullptr, nullptr);
        vm.contacts = {};
        vm.contact = nullptr;
        vm.emissions = nullptr;
        commands_.resize(start);
        if (!e->error.empty()) {
            emissions_.resize(before);
            e->active = false;
            e->stopped = true;
            e->vm.reset();
            LOG_WARN("Overlay %s stopped: %s", e->id.c_str(), e->error.c_str());
        }
    }
    return emissions_;
}

CameraPose apply(const Camera& in, const Lens& lens) {
    CameraPose p{in.eye, in.view_matrix, in.fov};
    if (lens.widen != 1 && std::isfinite(lens.widen) && lens.widen > 0) {
        const float fov = 2 * std::atan(std::tan(in.fov * 0.5f) * lens.widen);
        p.fov = std::clamp(fov, std::min(in.fov, kMinFov), std::max(in.fov, kMaxFov));
    }
    // The view's rows are its right, up and back axes in the world.
    const render::Mat4& v = in.view_matrix;
    for (int axis = 0; axis < 3; ++axis) {
        const float d = axis == 0 ? lens.right : axis == 1 ? lens.up : lens.back;
        if (d == 0) continue;
        p.eye = p.eye + render::Vec3{v.at(axis, 0), v.at(axis, 1), v.at(axis, 2)} * d;
        p.view.at(axis, 3) -= d;
    }
    return p;
}

bool Host::camera(const Camera& in, CameraPose& out) {
    if (!camera_active()) {
        motion_.valid = false;
        return false;
    }
    // The followed car's axes (its model's front is at -z) and its motion along them.
    const render::Mat4& b = in.body;
    const auto axis = [&](int c) { return render::normalize({b.at(0, c), b.at(1, c), b.at(2, c)}); };
    const render::Vec3 right = axis(0), up = axis(1), forward = axis(2) * -1.0f;
    const render::Vec3 v{render::dot(in.velocity, right), render::dot(in.velocity, up), render::dot(in.velocity, forward)};
    CameraFrame f;
    f.in = &in;
    const double dt = in.time - motion_.time;
    // dt is the race time since the last picture, however many steps that was: 0 while paused, more
    // while fast-forwarding. Only the game's cut (a new shot, a seek, a restart) or time going back
    // starts the view again.
    f.cut = in.cut || !motion_.valid || in.focus != motion_.focus || in.view != motion_.view || dt < 0;
    f.dt = f.cut ? 0 : dt;
    // A held car state (several pictures between two simulation steps) changes only at the step:
    // measure each change over the time since that value last changed. A value held for longer
    // than a step could hold it is still.
    constexpr double kStill = 0.1;
    std::array<float, 4> travel{};
    for (size_t i = 0; i < 4; ++i) travel[i] = in.wheels[i].travel;
    const render::Vec3& w = in.velocity;
    if (f.cut) {
        motion_.accel = {}, motion_.velocity = w, motion_.time_moved = in.time;
        motion_.travel_speed = {}, motion_.travel = travel, motion_.time_travelled = in.time;
    } else {
        if (w.x != motion_.velocity.x || w.y != motion_.velocity.y || w.z != motion_.velocity.z) {
            const double span = in.time - motion_.time_moved;
            if (span > 0) motion_.accel = (w - motion_.velocity) * float(1 / span);
            motion_.velocity = w, motion_.time_moved = in.time;
        } else if (in.time - motion_.time_moved > kStill) {
            motion_.accel = {};
        }
        if (travel != motion_.travel) {
            const double span = in.time - motion_.time_travelled;
            if (span > 0)
                for (size_t i = 0; i < 4; ++i) motion_.travel_speed[i] = float((travel[i] - motion_.travel[i]) / span);
            motion_.travel = travel, motion_.time_travelled = in.time;
        } else if (in.time - motion_.time_travelled > kStill) {
            motion_.travel_speed = {};
        }
    }
    motion_.time = in.time, motion_.focus = in.focus, motion_.view = in.view, motion_.valid = true;
    f.speed = v.z;
    // (the world's change of velocity along the car's axes now: a turn's pull shows across)
    f.accel = {render::dot(motion_.accel, right), render::dot(motion_.accel, up), render::dot(motion_.accel, forward)};
    f.travel_speed = motion_.travel_speed;
    const render::Vec3 origin{b.at(0, 3), b.at(1, 3), b.at(2, 3)};
    f.distance = render::length(origin - in.eye);
    // The car's box in the 4:3 picture: -1 at its left and bottom edges, 1 at its right and top.
    const float half = std::tan(in.fov * 0.5f);
    if (in.box_hi.x > in.box_lo.x && half > 0) {
        f.box = true;
        f.left = f.bottom = 1e9f, f.right = f.top = -1e9f;
        for (int k = 0; k < 8; ++k) {
            const render::Vec3 corner{k & 1 ? in.box_hi.x : in.box_lo.x, k & 2 ? in.box_hi.y : in.box_lo.y,
                                      k & 4 ? in.box_hi.z : in.box_lo.z};
            const render::Vec3 c = in.view_matrix.transform_point(b.transform_point(corner));
            if (-c.z < 0.05f) {
                f.box = false, f.behind = true;
                break;
            }
            const float x = c.x / -c.z / half, y = c.y / -c.z / (half * 0.75f);
            f.left = std::min(f.left, x), f.right = std::max(f.right, x);
            f.bottom = std::min(f.bottom, y), f.top = std::max(f.top, y);
        }
    }
    Lens lens;
    for (auto& e : mods_) {
        if (!e->camera || !e->active) continue;
        if (!e->vm) {
            LOG_INFO("Starting Lua overlay '%s' (%.12s)", e->id.c_str(), e->digest.c_str());
            e->vm = std::make_unique<Vm>(*e, commands_, bindings_);
        }
        const auto start = commands_.size();
        e->vm->opponents_available = true;
        e->vm->feed = nullptr;
        e->error = e->vm->call(f);
        commands_.resize(start); // (no drawing from on_camera)
        if (!e->error.empty()) {
            e->active = false;
            e->stopped = true;
            e->vm.reset();
            LOG_WARN("Overlay %s stopped: %s", e->id.c_str(), e->error.c_str());
            continue;
        }
        const Lens& l = e->vm->lens;
        lens.widen *= l.widen, lens.right += l.right, lens.up += l.up, lens.back += l.back;
    }
    lens.widen = std::clamp(lens.widen, kMinWiden, kMaxWiden);
    lens.right = std::clamp(lens.right, -kMaxEyeOffset, kMaxEyeOffset);
    lens.up = std::clamp(lens.up, -kMaxEyeOffset, kMaxEyeOffset);
    lens.back = std::clamp(lens.back, -kMaxEyeOffset, kMaxEyeOffset);
    if (lens == Lens{}) return false;
    out = apply(in, lens);
    return true;
}

void Host::observe(Race sample) {
    const auto policy = access(Hook::Hud, sample.online);
    if (policy == net::HudPolicy::Off) return;
    feed_.observe(std::move(sample), policy == net::HudPolicy::Full);
    export_results();
}

void Host::export_results() {
    const Race& race = feed_.race();
    if (!save_results_ || !race.complete || race.online || race.mode == Mode::Replay ||
        data_dir_.empty() || access(Hook::Hud, false) != net::HudPolicy::Full) return;
    // Leave a useful result as soon as the game opens the results panel, then refresh
    // when another entry finishes. The player can leave the event before the last car.
    const int finished = int(std::count_if(race.standings.begin(), race.standings.end(),
                                           [](const Entry& e) { return e.finished; }));
    if (finished <= exported_finishers_) return;
    exported_finishers_ = finished;
    const std::string file = data_dir_ + "race-results.json";
    const auto text = feed_.summary();
    if (!write_host_file(file + ".tmp", {reinterpret_cast<const u8*>(text.data()), text.size()}) ||
        !host_rename(file + ".tmp", file))
        LOG_WARN("Could not save race results to %s", file.c_str());
    else LOG_INFO("Wrote race results to %s", file.c_str());
}

void Host::begin_race(std::string_view data_dir) {
    data_dir_ = data_dir;
    if (!data_dir_.empty() && !data_dir_.ends_with('/')) data_dir_ += '/';
    save_results_ = false;
    exported_finishers_ = -1;
    feed_ = {};
    hidden_ = 0;
    cut_ = {};
    for (auto& m : mods_)
        if (m->hook == Hook::Hud) m->vm.reset();
}

std::span<const Command> Host::draw(const Hud& hud, SoundQueue* sounds) { return run(Hook::Hud, &hud, nullptr, sounds); }
std::span<const Command> Host::draw(const Graph& graph) { return run(Hook::EngineCurve, nullptr, &graph); }

std::span<const Command> Host::run(Hook hook, const Hud* hud, const Graph* graph, SoundQueue* sounds) {
    commands_.clear();
    hidden_ = 0;
    cut_ = {};
    const auto policy = access(hook, hud && hud->online);
    if (policy == net::HudPolicy::Off) return {};
    // The player's finish, not yet seen by a script.
    const bool under_results = hud && hud->results_time >= 0;
    const bool finish_event = under_results &&
        std::any_of(feed_.events().begin(), feed_.events().end(), [&](const Event& event) {
            return std::string_view(event.type) == "finish" &&
                   std::any_of(feed_.race().standings.begin(), feed_.race().standings.end(),
                               [&](const Entry& p) { return p.player && p.id == event.id; });
        });
    for (auto& e : mods_) {
        if (sounds && e->muted) sounds->stop(e->id);
        if (e->hook != hook || !e->active) continue;
        if (hud && !e->broadcast && (hud->mode != Mode::Drive || hud->finished)) continue;
        if (e->broadcast && (feed_.race().online != hud->online || feed_.race().mode != hud->mode ||
            feed_.full() != (policy == net::HudPolicy::Full))) continue;
        const bool shown = !under_results || (e->after_finish && hud->results_time < kAfterFinishSeconds + kAfterFinishFade);
        if (!shown && !(finish_event && e->broadcast)) continue;
        if (!e->vm) {
            LOG_INFO("Starting Lua overlay '%s' (%.12s)", e->id.c_str(), e->digest.c_str());
            e->vm = std::make_unique<Vm>(*e, commands_, bindings_);
        }
        const auto start = commands_.size();
        e->vm->opponents_available = policy == net::HudPolicy::Full;
        e->vm->sound_queue = sounds;
        e->vm->feed = e->broadcast ? &feed_ : nullptr;
        e->error = e->vm->call(hud, graph);
        e->vm->sound_queue = nullptr;
        if (!e->error.empty()) {
            commands_.resize(start);
            e->active = false;
            e->stopped = true;
            e->vm.reset();
            LOG_WARN("Overlay %s stopped: %s", e->id.c_str(), e->error.c_str());
        } else {
            if (shown) {
                hidden_ |= e->vm->hidden;
                if (e->vm->cut.id) cut_ = e->vm->cut;
            } else {
                commands_.resize(start);
            }
            save_results_ |= e->vm->save_results;
            if (sounds) {
                if (e->vm->stop_sounds) sounds->stop(e->id);
                else if (e->vm->clear_pending) sounds->stop(e->id, true);
                for (auto& phrase : e->vm->phrases) sounds->add(e->id, std::move(phrase));
            }
        }
    }
    if (hud) {
        feed_.consume();
        export_results();
    }
    return commands_;
}

} // namespace gt3r::overlay
