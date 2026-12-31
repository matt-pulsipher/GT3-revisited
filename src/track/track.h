#pragma once

// Track runtime (milestone M2): everything the simulation and the race scene
// need to know about a course at run time, built from the decoded GTRW road
// data (src/formats/course/road.h) and AI lines.
//
//   auto track = track::Track::load(vfs, "trialmt");          // courses/US/trialmt (NTSC-U)
//   sim::SurfaceHit h = track->probe(x, z, wheel_y + 1.0f);  // sim::TrackQuery
//   track::Pose p = track->grid_pose(0);                     // start slot 0
//   track::LapTimer timer(*track);  timer.update(car_pos, race_time);
//
// Frames and units are those of src/sim/sim_types.h: world = right-handed,
// +Y up, metres; car frame nose towards -Z. Track distance ("s") is metres
// along the lap from the start/finish line, in [0, length()).
//
// See docs/dev/TRACK.md for behaviour details (off-road fallback, bridges,
// wall contact, lap timing rules).

#include "formats/course/ai_lines.h"
#include "formats/course/driver_sets.h"
#include "formats/course/road.h"
#include "sim/sim_types.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r {
class Vfs;
}

namespace gt3r::track {

// Raw SurfaceHit::surface values produced by Track::probe():
//   bits 0-7  material (GTRW triangle +0x08), bits 8-15 flags (triangle +0x0C).
// Material meanings come from where each value lies on the courses (top-down
// maps of all 80 US courses); see docs/formats/course.md for the evidence.
enum class Surface : u8 {
    Tarmac,   // material 0: racing surface (and pit lane)
    Kerb,     // material 1: thin strips along corner edges
    Grass,    // material 2: verges
    Gravel,   // material 3: wide run-off on corner exits (Midfield, Laguna, Slalom)
    Sand,     // material 4: run-off traps, Laguna Seca only
    Dirt,     // material 5: rally stages (Tahiti, Swiss Alps)
    Paving,   // material 7: road sections in Rome / Grand Valley / Deep Forest (cobbles?)
    Loose,    // material 8: patches on Swiss Alps (smtsouth); name is a guess (the game gives it the road tyre compound)
    Rough,    // material 9: road sections on Akasaka and Special Stage Route 5
    OffRoad,  // no road triangle below the point (see TRACK.md)
    Unknown,  // material 6 or > 9 (not seen on the disc)
};

const char* surface_name(Surface s);
// Typed class of a raw SurfaceHit::surface value (from its material byte).
Surface surface_type(u32 raw);
inline u8 surface_material(u32 raw) { return u8(raw); }
inline u8 surface_flags(u32 raw) { return u8(raw >> 8); }
// Flag bits (triangle +0x0C).
constexpr u8 kSurfacePitLane = 0x01; // pit lane: the game counts wheels on it (pit logic)
constexpr u8 kSurfaceWet = 0x02;     // wet road: wet circle tests and Route 5 (not route5_dry)
constexpr u8 kSurfaceFlag4 = 0x04;   // only on 80 triangles of L_testcourse1
constexpr u8 kSurfaceCovered = 0x08; // tunnels / covered sections (hypothesis)
constexpr u8 kSurfaceZone = 0x10;    // stripes across the road and some zones (hypothesis)
// The surface index the game's tyre code uses (0..14): the material, except
// on wet triangles where materials 0 and 7 become 12, 1 becomes 13, 9 becomes 14.
int surface_physics_index(u32 raw);

// A placement in the world: position on the road surface and orientation of
// the car frame (nose -Z) facing along the lap.
struct Pose {
    sim::Vec3 position;
    sim::Quat orientation;
    sim::Vec3 forward{0, 0, -1}; // world direction of the car's nose (unit, horizontal)
    float yaw = 0;               // rotation about +Y applied to the car frame (radians)
};

// Projection of a point onto the lap.
struct TrackPosition {
    float distance = 0;   // metres along the lap from the start line, [0, length)
    float lateral = 0;    // signed offset from the centre line, + = left of travel direction
    sim::Vec3 centre;     // closest centre-line point (y from the road)
    sim::Vec3 direction;  // unit travel direction of the centre line there (horizontal)
};

// Wall point flags (upper half of the GTRW wall point tag, read by the game
// as the u16 at point +0x0E).
constexpr u16 kWallCorner = 0x0001; // vertex also tested against the car's edges
constexpr u16 kWallSensor = 0x0002; // segment starting here only records crossings (none on the US disc)

struct WallPoint {
    sim::Vec3 pos;
    u16 flags = 0;
};

// One wall polyline. When `closed`, the last point links back to the first
// (the game's loops: the last tag holds -count); edge i runs from point i to
// point (i + 1) % size.
struct WallLine {
    std::vector<WallPoint> points;
    bool closed = false;
};

// Contact between a sphere and the trackside walls/barriers. Walls are
// vertical: the test is done in the XZ plane against wall polylines.
struct WallContact {
    bool hit = false;
    sim::Vec3 point;       // closest point on the wall (y = query y)
    sim::Vec3 normal;      // horizontal unit vector from the wall towards the query centre (behind the wall: the
                           // wall's own normal, towards the drivable side)
    float penetration = 0; // radius - distance (> 0 when hit; behind the wall: radius + the depth behind it)
    int wall = -1;         // index into walls()
    int edge = -1;         // segment index within that polyline
};

class Track : public sim::TrackQuery {
public:
    // Loads courses/<region>/<label> through the VFS. Throws FormatError when
    // the file is missing or malformed.
    static std::unique_ptr<Track> load(const Vfs& vfs, std::string_view label);
    // From an already read (decompressed) course file.
    static std::unique_ptr<Track> from_course_file(ByteSpan data, std::string label = {});
    // From a decoded road (and optional AI lines); used by tests.
    Track(course::Road road, course::AiLines ai = {}, std::string label = {});
    ~Track() override;

    Track(const Track&) = delete;
    Track& operator=(const Track&) = delete;

    const std::string& label() const { return label_; }
    const course::Road& road() const { return road_; }
    const course::AiLines& ai_lines() const { return ai_; }
    // The course's AI driver parameter sets (course file slots 37-40, ai §9.1); empty for
    // tracks built from a road alone unless set.
    const course::DriverSets& driver_sets() const { return driver_sets_; }
    void set_driver_sets(const course::DriverSets& sets) { driver_sets_ = sets; }
    float length() const { return length_; }

    // --- surface (sim::TrackQuery) ------------------------------------------
    // Highest road triangle under (x, z) at or below y_max, through the course's
    // lookup grid when it validates, else one built at load time; overlapping road
    // (bridges, tunnels) resolves by y_max. Misses return hit = false, surface = 0, segment = -1.
    sim::SurfaceHit probe(float x, float z, float y_max) const override;
    // Like probe(), but off the road mesh it returns a ground estimate (the height of the
    // nearest road vertex within about 24 m, else the centre line's; normal up, surface 0); hit stays false.
    sim::SurfaceHit probe_or_ground(float x, float z, float y_max) const;

    // --- start grid ----------------------------------------------------------
    int grid_count() const { return int(road_.grid.size()); }
    // Slot i (0 = pole). Position on the road surface; facing along the lap.
    Pose grid_pose(int slot) const;

    // --- walls ---------------------------------------------------------------
    const std::vector<std::vector<course::Vec3>>& walls() const { return road_.walls; }
    // The same polylines with per-point flags and closure (edge indices in
    // WallContact refer to these, including the closing edge).
    const std::vector<WallLine>& wall_lines() const { return wall_lines_; }
    // Deepest contact of a sphere (centre, radius) with any solid wall edge
    // (sensor edges are skipped; closed lines include their closing edge),
    // ignoring walls whose height span (with a few metres of margin) does not
    // include centre.y. hit = false when nothing is within `radius` and the centre is not
    // just behind a wall (up to 2 m, within the edge's span).
    WallContact wall_contact(const sim::Vec3& centre, float radius) const;
    // All contacts (one per wall edge touched), for box-shaped bodies the
    // caller can test each corner sphere.
    void wall_contacts(const sim::Vec3& centre, float radius, std::vector<WallContact>& out) const;

    // --- lap geometry --------------------------------------------------------
    // Projects (x, z) onto the centre line. `hint` (a previous distance, or a negative value for none) prefers
    // +-hint_window metres, which keeps the result stable where the track passes near itself; with no match
    // there, or only a distant one, the whole lap is searched.
    TrackPosition locate(const sim::Vec3& p, float hint = -1, float hint_window = 150) const;
    // Centre-line point at track distance s (wrapped) with lateral offset d.
    sim::Vec3 point_at(float s, float lateral = 0) const;
    sim::Vec3 direction_at(float s) const;
    // The width of the racing surface there, pit lane left out (0 where the gates found none).
    float width_at(float s) const;
    // A pose on the centre line (lateral 0) at track distance s, facing along
    // the lap (the grid's fallback; the track survey's checks).
    Pose centre_pose(float s) const;

    // AI line `index` (0 = racing line; < 0 = the first non-empty line of
    // 0, 1, 2, 5, 6 with at least two points, since some courses leave line 0 empty) as a
    // dense polyline about `step` metres apart: the line's straights and arcs
    // (AiLine::sample_arcs), closed when its points cover most of the lap, each
    // point at the road's height there. Empty if the line is absent.
    std::vector<sim::Vec3> racing_line(int index = -1, float step = 2.0f) const;

    // Checkpoint lines in lap order (by distance).
    const std::vector<course::Checkpoint>& checkpoints() const { return cps_; }

    // Diagnostics: "game" when the course's own lookup grid is used, "built"
    // when it was missing or failed validation and a grid was built instead.
    const char* index_source() const;

    struct Impl;

private:
    std::string label_;
    course::Road road_;
    course::AiLines ai_;
    course::DriverSets driver_sets_;
    float length_ = 0;
    std::vector<course::Checkpoint> cps_; // sorted by distance
    std::vector<WallLine> wall_lines_;
    std::unique_ptr<Impl> impl_;
};

// The course's split points for the race display (presentation §D6): the road markers of
// kind 2 with a second field of 0, in table order, at most 3 (with the line, 4 timing points
// a lap). Every race course has 2 or 3.
std::vector<float> display_checkpoints(const course::Road& road);

// Lap timing for one car. Track distance is followed continuously (each
// update searches near the previous distance), and the unwrapped progress
// must climb through a whole lap length before the next start-line crossing
// counts, so reversing over the line or cutting across the infield does not
// count laps. Sectors split the lap into `sector_count` equal track-distance
// parts unless set explicitly.
// Times are the original's race clock (presentation §B9): 1/3000 s
// units, a crossing timed at the clock before the tick plus trunc(f x the tick's units), f =
// the tick's fraction at the line on track progress, ms = floor(units / 3). Every time is
// whole milliseconds.
//
// Checkpoints (presentation §D6): the course's split points (display_checkpoints), crossed
// in order once the car is on its timed laps and not frozen; only the next one counts (a
// car that misses one gets no further splits that lap). Each update lists its checkpoint
// and line crossings (crossings()), timed like the line.
class LapTimer {
public:
    explicit LapTimer(const Track& track, int sector_count = 3);

    struct Crossing {
        int point = 0;          // checkpoint index; at the line, the checkpoints passed this lap
        bool line = false;      // a completed lap (not the first crossing that starts lap 1)
        int lap = 0;            // laps completed before it (0 = the first lap)
        long long ms = 0;       // race clock (ms)
        long long split_ms = 0; // since the lap's start (at the line: the lap time)
    };

    // Feed the car position every tick with the race clock in seconds after this tick's
    // advance (0 = GO). Returns true on the tick a lap was completed.
    bool update(const sim::Vec3& position, double time);
    // The checkpoint and line crossings of the last update(), in order.
    const std::vector<Crossing>& crossings() const { return crossings_; }
    // Split points (track distances); by default the course's (display_checkpoints).
    void set_checkpoints(std::vector<float> distances) { checkpoints_ = std::move(distances); }
    const std::vector<float>& checkpoints() const { return checkpoints_; }
    // Resets to "before the start line".
    void reset(double time = 0);
    // Re-locates the car without counting progress.
    void teleport(const sim::Vec3& position);
    // Where lap 1 is timed from: the first line crossing (the default: time trials, free runs,
    // flying licence tests), or GO, clock 0 (races, standing licence tests: the start-line
    // crossing does not start it). `before_line`: the current lap time runs from GO before
    // the car reaches the line (races); else it shows 0 until then. Kept by reset().
    void set_lap1_from_go(bool from_go, bool before_line = true) { from_go_ = from_go, time_before_line_ = before_line; }
    // A finished car: no more laps, splits or lap records (its lap count stops); the current lap's clock
    // runs on and distance is still followed.
    void freeze() { frozen_ = true; }

    void set_sector_distances(std::vector<float> ends); // ascending, last = lap length

    // The race clock (ms) at which a mark at unwrapped progress `line` was passed between
    // `before` and `after` on the tick from `t_prev` to `t` (clock seconds): the clock before
    // the tick plus the truncated fraction of the tick, in 1/3000 s units, then floor(units / 3).
    static long long crossing_ms(double before, double after, double line, double t_prev, double t);

    int laps_completed() const { return laps_; }
    bool lap_started() const { return started_; }
    double current_lap_time(double now) const;
    double last_crossing_time() const { return last_cross_ms_ / 1000.0; } // the last lap's end (< 0: none)
    double last_lap_time() const { return last_lap_; }          // < 0 until a lap is done
    double best_lap_time() const { return best_lap_; }          // < 0 until a lap is done
    int current_sector() const { return sector_; }
    const std::vector<double>& sector_times() const { return sector_times_; }      // current lap
    const std::vector<double>& last_sector_times() const { return last_sectors_; } // previous lap
    float distance() const { return distance_; }         // current track distance
    float lap_progress() const;                          // 0..1 within the current lap
    // The race progress from the start line, unwrapped and signed (negative before the line on
    // the grid); monotonic when driving forwards, decreases when reversing.
    double race_distance() const;
    // True after the car has moved backwards along the lap for a while.
    bool wrong_way() const { return wrong_way_; }

private:
    // The clock in whole ms at a time (floor(units / 3)).
    static long long clock_ms(double t);

    const Track* track_; // (a pointer: a timer can be copied and assigned, its state put back)
    int sector_count_;
    std::vector<float> sector_ends_;
    float distance_ = 0;
    bool located_ = false;
    bool started_ = false;
    bool from_go_ = false, time_before_line_ = true, frozen_ = false;
    int laps_ = 0;
    double prev_time_ = 0; // the clock at the last update (= before this tick's advance)
    long long lap_start_ms_ = 0, sector_start_ms_ = 0, last_cross_ms_ = -1;
    double last_lap_ = -1, best_lap_ = -1;
    int sector_ = 0;
    std::vector<double> sector_times_, last_sectors_;
    std::vector<float> checkpoints_;
    int next_cp_ = 0; // the checkpoint the car must cross next this lap
    std::vector<Crossing> crossings_;
    double progress_ = 0;  // unwrapped track distance (0 = start line, lap k ends at k * length)
    float backwards_ = 0; // metres travelled backwards recently
    bool wrong_way_ = false;
};

} // namespace gt3r::track
