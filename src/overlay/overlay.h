#pragma once

// The host owns the only connection between a mod and the game. The interpreter receives
// copies of these values and returns a list of drawing commands, never game objects.
#include "base/bytes.h"
#include "overlay/race_feed.h"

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

struct Setting {
    std::string key, label;
    bool toggle = false;
    int min = 0, max = 1, step = 1, value = 0;
    bool operator==(const Setting&) const = default;
    int count() const { return (max - min) / step + 1; }
    std::string text(int i) const { return toggle ? (i ? "On" : "Off") : std::to_string(min + step * i); }
};

struct Manifest {
    bool broadcast = false, director = false, results = false;
    std::map<std::string, std::string> images;
    Hook hook = Hook::Hud;
    std::string script, error;
    std::vector<Setting> settings;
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

struct Command {
    enum Kind { Line, Rect, Circle, Text, Sprite, Image } kind;
    float x, y, w, h, angle; // line: w,h are the endpoint, angle is the stroke width
    u32 color;
    std::string text;
    std::shared_ptr<const PngImage> image = {};
};

struct Extension {
    std::string id, section, digest, error;
    Hook hook = Hook::Hud;
    bool approved = false, active = false;
    bool broadcast = false, director = false, results = false;
    std::map<std::string, std::shared_ptr<const PngImage>, std::less<>> images;
    const char* permissions() const;
    std::vector<Setting> settings;
    Bytes source;
    bool available() const { return !digest.empty(); }
    void allow(IniDocument& config, bool on) const;
    void set(IniDocument& config, size_t index, int choice) const;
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
    RaceFeed feed_;
    std::string data_dir_;
    unsigned hidden_ = 0;
    Cut cut_;
    bool save_results_ = false;
    int exported_finishers_ = -1;
    void export_results();
    std::span<const Command> run(Hook hook, const Hud* hud, const Graph* graph);
};

} // namespace overlay
} // namespace gt3r
