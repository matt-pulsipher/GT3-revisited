#pragma once

// The host owns the only connection between a mod and the game. The interpreter receives
// copies of these values and returns a list of drawing commands, never game objects.
#include "base/bytes.h"
#include "vfs/mod_settings.h"
#include "overlay/race_feed.h"
#include "render/math3d.h"

#include <array>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <string_view>
#include <vector>

struct lua_State;

namespace gt3r {
class IniDocument;
class Vfs;
struct PngImage;

namespace overlay {

class SoundQueue;

enum class Hook { Hud, EngineCurve };

// What an API 2 script may do besides drawing race information.
struct Permissions {
    bool director = false, results = false, camera = false, effects = false, gtauto = false;
};

// A new permission needs its flag above and a row in permission_list (manifest.cpp). The key in [extension], the approval
// and the texts the player reads come from there.
struct Permission {
    bool Permissions::*on;
    const char* key;
    const char *section, *action, *summary; // for a mod that asks for this alone
    const char *topic, *change, *ability;   // in a list with others: "Cameras and ...", "Allow camera changes and ...", "Can switch views and ..."
};
std::span<const Permission> permission_list();
std::string joined(std::span<const std::string_view> parts); // "a, b and c"

struct Manifest : Permissions {
    bool broadcast = false;
    bool after_finish = false; // keeps drawing for a while under the results (no extra access)
    std::map<std::string, std::string> images, sounds;
    Hook hook = Hook::Hud;
    std::string script, error;
    std::vector<ModSetting> settings;
};
Manifest manifest(const IniDocument& ini);

// Ground plane in metres. forward and right are the vehicle's unit axes.
struct Vehicle {
    float x = 0, z = 0, forward_x = 0, forward_z = 1, right_x = 1, right_z = 0;
    float width = 0, length = 0;
    int id = 0;
};
// The player's car as set up for this race, parts and settings included. It stays the same until begin_race.
enum class Gearbox { Stepped, Stepless, Single };
struct CarSheet {
    struct Point { float rpm, torque; }; // N m at full throttle
    float mass = 0;                      // kg with the driver, without fuel
    int idle = 0, rev_limit = 0, upshift = 0; // rpm
    bool turbo = false;
    std::vector<Point> torque;
    Gearbox gearbox = Gearbox::Stepped;
    std::vector<float> ratios; // engine turns per wheel turn, first gear on; a stepless gearbox's lowest and highest
    float reverse = 0;
};
// The course as this race runs it. Distances are metres along the lap from the start line, as the cars' are; below 0: none.
struct CourseSheet {
    struct Point { float x, y, z, width; }; // the road's middle, y up
    bool loop = true;
    float start = -1, finish = -1; // a race over a part of the road
    std::vector<float> sectors;    // the lines between them
    float pit_entry = -1, pit_exit = -1;
    float line_start = 0, line_step = 0; // point i is at line_start + i x line_step
    std::vector<Point> line;
};
struct Hud {
    float width = 0, height = 0;
    double time = 0; // simulation seconds
    float speed = 0, rpm = 0, redline = 0, throttle = 0, brake = 0;
    int gear = 0, lap = 0, position = 0;
    double lap_time = -1, best_lap = -1;
    float progress = -1; // fraction of a lap, if available
    bool onboard = false;
    Mode mode = Mode::Drive;
    bool finished = false;
    // Seconds since the finish while the results have taken the race display's place in a live race, else
    // negative. Only the mods with after_finish show then; the others run just for the finish event.
    double results_time = -1;
    bool online = false; // remains true even if this online race loses the connection
    Vehicle player;
    std::vector<Vehicle> opponents;
    // Broadcast (API 2) scripts only. `car` is empty when rpm and gear are another car's, and in replays; the rest
    // reads as absent then.
    std::shared_ptr<const CarSheet> car;
    bool clutch_closed = true;
    int tcs = -1, asm_ = -1;           // 0 off, 1 on, 2 acting; -1 unknown
    int suggested_gear = -1;           // -1 none
    std::optional<float> boost;        // a turbocharger's pressure above the atmosphere's, bar
    std::optional<float> nitrous;      // the share left
    std::optional<float> lateral_g;    // + pushes the driver to the right
    const char* gauges = nullptr;      // the stock instruments' layout
    std::shared_ptr<const CourseSheet> course; // broadcast scripts only, replays too
};
struct Graph {
    struct Point { float x, y; }; // fractions of the graph, y up
    std::span<const Point> points;
    float width = 0, height = 0;
    int min_rpm = 0, max_rpm = 0;
    bool power = false;
    u32 color = 0; // RRGGBBAA
};

// The picture one view shows this frame, before any mod changes it (Host::camera). Render state
// only: the simulation never reads it or the result.
struct Camera {
    std::string_view view; // see docs/OVERLAYS.md, on_camera
    Mode mode = Mode::Drive;
    bool cut = false;      // the view starts again with this picture: a new shot, a seek, a restart
    double time = 0;       // the race clock of the picture, seconds; it stands still while paused
    render::Vec3 eye;
    render::Mat4 view_matrix; // world to view: x right, y up, looking along -z
    float fov = 1;         // radians across the 4:3 picture every screen shows
    float zoom = 1;        // the player's zoom on this shot, included in fov: 2 halves the lens
    int focus = 0;         // the followed entry
    render::Mat4 body;     // the followed car's model frame to world
    render::Vec3 box_lo, box_hi; // its box in the model frame; equal corners: no box
    render::Vec3 velocity; // world, metres per second
    struct Wheel {
        float travel = 0;    // metres from the wheel's rest, + compressed
        bool ground = false; // the tire touches the ground
    };
    std::array<Wheel, 4> wheels{}; // front left, front right, rear left, rear right
    bool has_wheels = false;
};
struct CameraPose {
    render::Vec3 eye;
    render::Mat4 view;
    float fov = 1; // radians across the 4:3 picture's width
};
// What the camera mods ask for, combined and bounded.
struct Lens {
    float widen = 1;                // the picture's half-width tangent scale
    float right = 0, up = 0, back = 0; // eye offset along the view's axes, metres
    bool operator==(const Lens&) const = default;
};
static constexpr float kMinWiden = 0.125f, kMaxWiden = 8, kMaxEyeOffset = 0.5f;
static constexpr float kMinFov = 1 * 3.14159265f / 180, kMaxFov = 120 * 3.14159265f / 180;
// `in` with `lens` applied: the eye moved along the view's own axes, the aim kept, the lens
// widened or narrowed within kMinFov .. kMaxFov (a lens already outside keeps its side).
CameraPose apply(const Camera& in, const Lens& lens);

// One race step's physical contacts. World coordinates are in metres, y up.
// Entry numbers start at one. A zero other denotes scenery.
struct Contact {
    int entry = 0, other = 0;
    render::Vec3 position, normal, velocity;
    float impulse = 0, sliding_speed = 0; // N s, m/s
    bool held = false;
};
struct Emission {
    render::Vec3 position, velocity;
    int count = 0; // sparks
};

inline constexpr size_t kMaxSounds = 512; // of one mod
// How long after_finish mods stay under the results, and the game's fade at the end of it.
inline constexpr double kAfterFinishSeconds = 3, kAfterFinishFade = 0.25;

struct Command {
    enum Kind { Line, Rect, Circle, Text, Sprite, Image } kind;
    float x, y, w, h, angle; // line: w,h are the endpoint, angle is the stroke width
    u32 color;
    std::string text;
    std::shared_ptr<const PngImage> image = {};
};

struct Extension : Permissions {
    std::string id, section, digest, error;
    Hook hook = Hook::Hud;
    bool approved = false, active = false;
    bool broadcast = false;
    std::map<std::string, std::shared_ptr<const PngImage>, std::less<>> images;
    std::map<std::string, std::string, std::less<>> sounds; // name -> host path
    std::string language = "en";
    bool muted = false; // the player turned this mod's sounds off
    bool after_finish = false;
    std::string permissions() const; // everything the player allows, in words
    std::vector<ModSetting> settings;
    Bytes source;
    bool available() const { return !digest.empty(); }
    void allow(IniDocument& config, bool on) const;
    void mute(IniDocument& config, bool on) const;
};

// Game code supplies its own Lua bindings. Callbacks are bound inside the VM's protected initialization.
struct GameBindings {
    void (*bind)(lua_State*, const Permissions&);
};

// A synchronous offline call. Only invoke() runs under Lua, so keep destructors outside it.
// A failed mod loses just its own output. No call context survives the invocation.
struct OfflineCall {
    virtual int invoke(lua_State*, const Extension&) = 0;
    virtual void finish(bool success) = 0;
protected:
    ~OfflineCall() = default;
};
OfflineCall* current_call(lua_State*);

class Host {
public:
    explicit Host(const GameBindings* bindings = nullptr);
    virtual ~Host();
    // Load metadata only. A script starts on the first eligible draw, never at mod installation.
    void reload(const Vfs* vfs, const IniDocument& config, std::string_view disc = {});
    const Extension* find(std::string_view id) const;
    // The game's language (its own code: US, GB, ES, ...), for the scripts' `language`. A change starts the scripts again.
    void set_language(std::string_view code);
    bool active(Hook hook, bool online = false) const;
    bool broadcast(bool online) const;
    bool director() const;
    // An approved camera mod is on and no online session is active. Callers also leave out
    // online races and split screen.
    bool camera_active() const;
    // Run every camera mod's on_camera for this picture. False (and `out` untouched) when
    // none is active or all of them leave the view as it is.
    bool camera(const Camera& in, CameraPose& out);
    // Offline only. Submit the whole step together so callbacks share a resource budget.
    bool effects_active() const;
    std::span<const Emission> contacts(std::span<const Contact> step);
    std::shared_ptr<const PngImage> find_image(std::string_view mod, std::string_view name) const;
    void begin_race(std::string_view data_dir = {});
    void observe(Race sample);
    unsigned hidden() const { return hidden_; }
    Cut cut() const { return cut_; }
    Cut take_cut() { auto c = cut_; cut_ = {}; return c; }
    // Valid until the next call. A failing callback loses its entire batch.
    // `sounds`: where sound.play goes; none when the game doesn't play them.
    std::span<const Command> draw(const Hud& hud, SoundQueue* sounds = nullptr);
    std::span<const Command> draw(const Graph& graph);

protected:
    bool offline_active(bool Permissions::*permission) const;
    void run_offline(bool Permissions::*permission, OfflineCall& call, std::string_view only = {});

private:
    const GameBindings* bindings_;
    struct Instance;
    std::vector<std::unique_ptr<Instance>> mods_;
    std::vector<Command> commands_;
    std::vector<Emission> emissions_;
    RaceFeed feed_;
    std::string data_dir_, language_ = "en";
    unsigned hidden_ = 0;
    Cut cut_;
    bool save_results_ = false;
    int exported_finishers_ = -1;
    void export_results();
    std::span<const Command> run(Hook hook, const Hud* hud, const Graph* graph, SoundQueue* sounds = nullptr);
    struct Motion {
        double time = 0;
        int focus = 0;
        std::string view;
        double time_moved = 0, time_travelled = 0;
        render::Vec3 velocity, accel; // world
        std::array<float, 4> travel{}, travel_speed{};
        bool valid = false;
    } motion_;
};

} // namespace overlay
} // namespace gt3r
