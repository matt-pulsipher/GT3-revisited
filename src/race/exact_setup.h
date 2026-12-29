#pragma once

// The exact core's race setup from the game's: the program's tables from the disc's CORE.GT3 (loaded once), the course
// (loaded once per course file), and each car's equipment (the database car, a variant or arcade car, a GT-mode garage
// car with its parts and settings) as GT3's race entries hold them.

#include "race/field.h"
#include "sim/car_spec.h"
#include "sim/exact/params_build.h"
#include "sim/exact/program_data.h"
#include "sim/exact/race.h"

#include <memory>
#include <optional>
#include <span>
#include <string>

namespace gt3r {
class Vfs;
namespace data {
class CarDatabase;
}
namespace game {
struct OnlineCar;
}
} // namespace gt3r

namespace gt3r::race {

namespace ex = sim::exact;

// The program data of the disc in `vfs` (its CORE.GT3): the open disc's as prepare_program_data worked it out (waiting for
// it when it is not done), the same object until the disc closes; a disc not prepared has its program checked here, on
// first use. Null with *error set only when the disc has no program that decodes.
std::shared_ptr<const ex::ProgramData> exact_program_data(const Vfs& vfs, std::string* error = nullptr);
// Starts working out the open disc's program data on a thread (App::open_disc), so the first race does not wait for it:
// exact_program_data gives it for that disc. The thread decodes its own copy of CORE.GT3. forget_program_data
// (App::close_disc) waits for it and drops it.
void prepare_program_data(const Vfs& vfs);
void forget_program_data();
// The program data a race record plays on: `d` when the record has its fingerprint, else `d`'s GT3 tables
// (ProgramData::gt3_tables: an online race's or one of the game's demos on a disc with changed tables); null for another
// program's or tables' record.
std::shared_ptr<const ex::ProgramData> record_program_data(const std::shared_ptr<const ex::ProgramData>& d, u64 program);
// Which physics a disc's races run on: the one place a game's core is chosen from its program. GT3's for GT3's releases
// and builds of GT3's code (own; with the disc's own values where it changes GT3's tables: ProgramData::changed); any
// other program races on GT3's core too (own false: GT3's tables where its own are not placed by GT3's code, its nearest
// release's rules for the routines not recognised) until a core of its own exists.
enum class RaceCore : u8 { Gt3 };
struct RacePhysics {
    RaceCore core = RaceCore::Gt3;
    bool own = true; // the disc's own game's physics
};
RacePhysics race_physics(const ex::ProgramData& d);
// "Gran Turismo 3".
const char* race_core_name(RaceCore c);
// Whose rules an online race follows (docs/dev/ONLINE.md "Model"): NTSC-U's on GT3's own tables on every disc of Gran
// Turismo 3's code, so players on any of its releases race one physics; unset (the disc's own rules and tables) on a Gran
// Turismo Concept release, whose lobby has players on that disc alone (net::OnlineDisc).
std::optional<sim::Program> online_rules(const ex::ProgramData& d);
// The program data online cars are built on (their digests, game::online_car_params): `d` with online_rules' rules.
ex::ProgramData online_program_data(const ex::ProgramData& d);
// The course of a course file (the last one loaded is kept: a restart and a replay of the race reuse it).
std::shared_ptr<const ex::RaceCourse> exact_course(ByteSpan course_file, const std::string& label, const ex::ProgramData& d);

// The equipment of a car source as GT3's race entry holds it: a garage car's parts and settings (make_equipment), an event
// entry's variant record or an arcade car's (variant_equipment; an arcade car's tyres switched to the stage's records), a
// database car with its own parts. nullopt with *error set for an unknown label. The race fits the course's tyres to it
// (sim::exact::course_tires).
// An electric mod car's motor, drivetrain and single reduction are its own (the race gives it the electric drive:
// sim::exact::electric_drive).
std::optional<ex::Equipment> exact_equipment(const data::CarDatabase& db, const ExactCarSource& src, std::string* error = nullptr);
// An online player's car (game::OnlineCar, docs/dev/ONLINE.md "Cars") as a car source: a garage car with its parts and
// settings, an arcade car with its chosen tyres (else its racing set) for the course (race::arcade_car_on's stage), a disc or
// mod car by its label, or with its parts and settings when the lobby gave it other tyres or settings;
// its engine condition (a garage car's) in *condition.
ExactCarSource exact_online_source(const data::CarDatabase& db, const game::OnlineCar& c, const std::string& course,
                                   sim::EngineCondition* condition = nullptr);
// A car's GT Mode grid figure (gt_grid_figure, race/field.h) from its race equipment, as GT3's grids build every entry for it:
// the showroom build with a fresh engine (sim::exact::showroom_build), the spec's mass over the power the menus show for its
// peak (sim::exact::shown_power; `hp`: in HP, BHP or CV).
int exact_grid_figure(const data::CarDatabase& db, const ex::ProgramData& d, const ex::Equipment& eq, bool hp);
// The base car (table 30 label) of a car source label.
std::string exact_base_car(const data::CarDatabase& db, const std::string& label);
// The base car of a car id the menus use (a database label without its leading '_'): the car itself, a variant's car, or
// an arcade car's when the database has it; empty when none is.
std::string menu_base_car(const data::CarDatabase& db, const std::string& id);
// The course category byte of a course (the course record's +8; 0 when the database has no record).
u8 exact_course_category(const data::CarDatabase& db, const std::string& course);
// A car's tyres for the race with a chosen tyre stage (Quick race, ExactHuman::tires; -1: the car's own): both tyres to the
// car's records of that stage when it has them, then the course's (sim::exact::course_tires): a dirt course's dirt tyres
// whatever was chosen, on a wet course the chosen stage's wet set (its stage + 13: Simulation, 9, races on 22).
void fit_chosen_tires(const data::CarDatabase& db, ex::Equipment& eq, int stage, u8 category);
// A hash of the game data a race on the exact core is built from besides the program's tables: the course file and, for
// every entry, the database records its equipment names (the car, each part, the tyre parts' compound, force and size
// records). A replay keeps it and is refused on data that differ (another disc's cars or courses, a changed mod car).
// `course` (when given, the one `course_file` was loaded into): the file's hash it holds.
u64 exact_data_fingerprint(const data::CarDatabase& db, std::span<const ex::StartEntry> entries, ByteSpan course_file,
                           const std::shared_ptr<const ex::RaceCourse>& course = {});
// Whether car 0 of a free practice on this course has a pit box (the stop line, AI line 4, has at least 4 points; with
// fewer the program reads outside the line, and the race start refuses the race). GT3 offers no free practice on such a
// course (every one on the discs is a dirt course, where its pre-race menu turns FREE RUN off).
bool exact_has_pit_box(const ex::RaceCourse& c);

} // namespace gt3r::race
