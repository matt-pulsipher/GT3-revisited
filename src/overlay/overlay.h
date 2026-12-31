#pragma once

// The host owns the only connection between a mod and the game. The interpreter receives
// copies of these values and returns a list of drawing commands, never game objects.
#include "base/bytes.h"
#include "vfs/mod_settings.h"
#include "overlay/race_feed.h"
#include "render/math3d.h"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r {
class IniDocument;
class Vfs;
struct PngImage;

namespace overlay {

enum class Hook { Hud, EngineCurve };

// What an API 2 script may do besides drawing race information.
struct Permissions {
    bool director = false, results = false, camera = false, effects = false, events = false, gtauto = false;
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
    std::map<std::string, std::string> images;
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
    bool online = false; // remains true even if this online race loses the connection
    Vehicle player;
    std::vector<Vehicle> opponents;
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

// A race an approved script adds to an event. `id` is the author's: with the mod and the series it names the race for good,
// wherever it ends up in the event.
struct EventRaceAddition {
    std::string mod, series, id, course;
    int laps = 0; // 0: the event's first race's
};

// A button an approved script puts on GT Auto's page.
struct GtAutoItem {
    std::string mod, id, label, tooltip;
    std::string icon; // one of the mod's images
};

// What a script answers to its button: a message, or a car to replace the current one with. The game asks the player in its
// own words (both cars, the price, what becomes of the old car).
struct GtAutoRequest {
    std::string message;
    std::string replace_car;
    std::string title; // one of the mod's images: the scene's title
    std::string working_message, done_message;
    s64 cost = 0;
    int paint = 0;
};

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
    std::string permissions() const; // everything the player allows, in words
    std::vector<ModSetting> settings;
    Bytes source;
    bool available() const { return !digest.empty(); }
    void allow(IniDocument& config, bool on) const;
};

class Host {
public:
    Host();
    ~Host();
    // Load metadata only. A script starts on the first eligible draw, never at mod installation.
    void reload(const Vfs* vfs, const IniDocument& config, std::string_view disc = {});
    const Extension* find(std::string_view id) const;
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
    // Offline only. The races the approved scripts add, in the mods' order; a script that fails adds none.
    bool events_active() const;
    std::vector<EventRaceAddition> collect_event_races(const std::function<bool(std::string_view)>& has_course);
    // Offline only. GT Auto's added buttons, in the mods' order, and what the script answers to one of them. A script that fails
    // adds none and asks for nothing.
    bool gtauto_active() const;
    std::vector<GtAutoItem> collect_gtauto_items();
    GtAutoRequest select_gtauto_item(std::string_view mod, std::string_view item, std::string_view car, std::string_view car_name,
                                     s64 credits, const std::function<bool(std::string_view)>& has_car);
    std::shared_ptr<const PngImage> find_image(std::string_view mod, std::string_view name) const;
    void begin_race(std::string_view data_dir = {});
    void observe(Race sample);
    unsigned hidden() const { return hidden_; }
    Cut cut() const { return cut_; }
    Cut take_cut() { auto c = cut_; cut_ = {}; return c; }
    // Valid until the next call. A failing callback loses its entire batch.
    std::span<const Command> draw(const Hud& hud);
    std::span<const Command> draw(const Graph& graph);

private:
    struct Instance;
    std::vector<std::unique_ptr<Instance>> mods_;
    std::vector<Command> commands_;
    std::vector<Emission> emissions_;
    RaceFeed feed_;
    std::string data_dir_;
    unsigned hidden_ = 0;
    Cut cut_;
    bool save_results_ = false;
    int exported_finishers_ = -1;
    void export_results();
    std::span<const Command> run(Hook hook, const Hud* hud, const Graph* graph);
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
