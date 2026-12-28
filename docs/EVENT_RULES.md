# Offline event rules

A mod can set up a particular race without changing any stock event, garage vehicle or game-wide option. Put an INI file in the mod's `events/` folder. Install and enable the mod, then choose its event in the game. No Lua approval is needed for an event. A [HUD mod](OVERLAYS.md) can display the race and issue offline camera requests. It has no input or simulation setters.

| Game | Example | Where to start |
| --- | --- | --- |
| GT3 Revisited | [Two Stints](../examples/mods/stints_gt3/events/cup.ini) | GT Mode → Race map → Custom Events → Two Stints |
| GT4 Revisited | [Two Stints](../examples/mods/stints_gt4/events/cup.ini) | Gran Turismo mode → Beginner Events → Two Stints |
| TT Revisited | [Tsukuba Sprint](../examples/mods/tt_sprint/events/sprint.ini) | Event creator → Event → Tsukuba Sprint → Ride |

Two Stints is a two-lap event. Everyone needs one service stop. Alexis hands over to Sam during the stop, Jules carries five seconds of starting penalties, and staying out costs a minute. In TT you start third against three named riders. The optional [TV Timing](../examples/mods/tv_timing) overlay shows the names and gaps in all three games.

The engines apply these settings only to supported single-player events. A lobby's HUD permission never enables them for an online race. Online, local split screen, practice, license tests and normal career events do not acquire rules from a nearby file. Installing an event makes it selectable. It has no effect on the other entries in a hall.

## File layout

Continue using the [custom event format](MODDING.md) for GT3 and GT4. Add `game = gt3`, `game = gt4` or `game = tt` to `[event]` to target one game. Without this field the two GT games use the original event loaders. TT only loads files explicitly marked `tt`. Match the labels to the player's disc. Keep files small and start with one round.

Here is a GT4 example. Save it as `mods/example/events/sprint.ini` inside a mod with a `mods/example/mod.ini` manifest.

```ini
[event]
game = gt4
title = Tsukuba Sprint
championship = no

[field]
opponents = nsx_r_02, ford_gt_05

[race1]
course = tsukuba
laps = 3
cars = 2
grid = listed
place = 2
start = standing
tire_wear = on

[race1.rules]
mandatory_stops = 1
missed_stop_s = 45
refuel_dl_s = 40
care_pct = 110

[race1.car2]
driver = Kim
class = GT
ballast_kg = 25
relief = Jo
change_at = 1
relief_speed_pct = 98

[race1.corner1]
car = 2
from_m = 80
to_m = 420
speed_pct = 95
brake_pct = 105
edge_cm = 25
kerb_pct = 60
```

- `cars` counts opponents. `grid = listed` takes the opponent pool in file order. GT races repeat the list if it is shorter than the grid. `place` is your starting place, with `1` on pole and `last` the default. In a championship the series can set later starting positions from the standings.
- `car1` is always the player in these events, including when starting last. `car2` is the first opponent, `car3` the second, up to `car32` in a supported field. These numbers match the overlay's entry IDs. Choose a listed grid to keep the same opponent in each slot. With a drawn grid the settings follow the slot regardless of the model drawn.
- Each `[raceN.rules]`, `[raceN.carK]` and `[raceN.cornerJ]` belongs to one existing `[raceN]`. Number races consecutively from 1. Omitted rules keep the game's behavior. Unknown keys in a rule section, duplicates and out-of-range values reject the event. Use plain integers with no unit suffix.
- The file supplies the rules. There is no extra settings page for each possible adjustment. Keep the source file with your mod. Review slot references after changing the grid.

## Rules and entries

| Section | Key and range | Effect |
| --- | --- | --- |
| `rules` | `mandatory_stops` 0–8 | Minimum service stops for each entrant. Default 0. |
| `rules` | `missed_stop_s` 1–3600 | Seconds per missing stop at the finish. Default 60. |
| `rules` | `contact_s`, `off_track_s` 0–300 | Seconds per new vehicle contact or excursion. Both default to 0. |
| `rules` | `refuel_dl_s` 1–255 | GT4 fuel rate in decilitres per second. For example, 40 gives 4 L/s. Omit it for the disc's rate. |
| `carK` | `driver`, `class` | Name and category used by broadcast overlays and results export. Each name takes 1–64 bytes. |
| `carK` | `ballast_kg` 0–200 | Extra kilograms for this start. The game's equipment limits still apply. |
| `carK` | `penalty_s` 0–3600 | Fixed seconds added to this entry's result. |
| `carK` | `relief`, `change_at` 1–8 | Name of the second driver and the numbered service stop at which the relief stint begins. Requires `driver` as well. |

A stop requirement needs a lap race longer than the number of stops and a course with working pits. Enable tire wear. The loader requests wear when it is omitted and rejects explicit `tire_wear = off` with required stops. Computer drivers request stops at intervals through the race. A pit-lane pass without service does not count. The required total for one entry is the greater of `mandatory_stops` and `change_at`. GT3 supports tire service. Only GT4 has a refueling control and it needs a race that counts fuel.

A driver change replaces the display name and, for computer driving, activates any relief settings. The player retains the controls. This does not transfer the controller, account, garage ownership or network seat. It also does not add a pit animation.

Penalties add time at classification. Lap times stay as driven. A later finisher can move ahead on corrected time. The contact rule charges the involved entries without assigning fault, ignores sustained contact and allows at most one new contact charge per entry per second. Off-track time applies on entry into an excursion, excluding pit service. Surface and impact detection depend on the title and course. Try both rules on the intended track before publishing the event.

## Computer drivers

Use these keys in `rules` for the field, `carK` for a single entry or `cornerJ` for part of the track. For the second driver put the `relief_` prefix on the entry's driving keys, as in `relief_brake_pct`. These controls change the computer driver's decisions. They leave the player's steering and pedals alone.

| Key | Range | Default | Effect |
| --- | --- | --- | --- |
| `speed_pct` | 50–150 | 100 | Scale the driver's target corner speed. |
| `brake_pct` | 50–150 | 100 | Scale planned braking distance. Higher generally means earlier braking. |
| `edge_cm` | 0–300 | 0 | Request extra clearance from the road edge in centimetres. |
| `kerb_pct` | 0–100 | 100 | Reduce willingness to use kerbs as this value approaches zero. |
| `care_pct` | 0–200 | 100 | Scale the extra margin taken in close traffic. |

Start with small changes. Targets depend on the vehicle, driving line, test speed and available road. Clearance adjustments use the game's road surface at the aim point and are bounded. A setting cannot guarantee a particular lap time or prevent all incidents.

Use `corner1` through `corner256`. Each needs whole-metre `from_m` and `to_m` values from 0 to 1,000,000, measured from the timing line, and at least one driving key. The range includes `from_m` and excludes `to_m`. Equal endpoints are invalid. A higher start than end crosses the line. Use positions on the circuit and include the approach if you want braking to change. In an overlay, `entry.progress * frame.track_length` shows the approximate position.

Omit `car` to affect all computer drivers in that section. Otherwise supply a one-based entry number. The engine takes the race settings first, then the car, then its relief settings after service, then matching corners in numeric order. A later section replaces only the keys it names. Percentages do not multiply together.

## TT presets

Use the [TT example](../examples/mods/tt_sprint/events/sprint.ini) as the starting point. Use a TT circuit, lap count and `grid = listed`. Specify up to three opponent bike labels and set `cars` to match. The player chooses their own bike. A file with multiple rounds offers each as a separate ride. TT supports driver names, classes, ballast, time penalties and the five driving settings. It rejects service stops, changes of rider and refueling. GT hall, prize and championship options do not create Tourist Trophy career content.

## Recordings and troubleshooting

The host captures rule values for the event and records them with the replay or supported suspend data. A replay still needs its normal disc and any required vehicle or course mods. Use a build that understands the event format. A recording made with the new settings may require a newer player. Older ordinary recordings keep their original defaults. The simulation never reads Lua state to reproduce a race.

When testing, run a baseline with the same field and no rule sections. Then change one setting and compare order, lap times and stop count using [Race Report](../examples/mods/race_report). Check the mod's status page and the game log for rejected fields, courses or vehicle labels. If the problem follows one event, include its INI, game revision, disc release and reproduction steps in the report to the mod author.
