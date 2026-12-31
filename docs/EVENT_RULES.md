# Offline event rules

A mod can set up a particular race without changing any stock event, garage vehicle or game-wide option. Put an INI file in the mod's `events/` folder. Install and enable the mod, then choose its event in the game. No Lua approval is needed for an event. A [HUD mod](OVERLAYS.md) can display the race and issue offline camera requests. It has no input or simulation setters.

| Game | Example | Where to start |
| --- | --- | --- |
| GT3 Revisited | [Two Stints](../examples/mods/stints_gt3/events/cup.ini) | GT Mode → Race map → Custom Events → Two Stints |
| GT4 Revisited | [Two Stints](../examples/mods/stints_gt4/events/cup.ini) | Gran Turismo mode → Beginner Events → Two Stints |
| TT Revisited | [Tsukuba Sprint](../examples/mods/tt_sprint/events/sprint.ini) | Event creator → Event → Tsukuba Sprint → Ride |
| TT Revisited | [Club Trophy](../examples/mods/tt_trophy/events/trophy.ini) | Event creator → Event → Club Trophy → Ride |

Two Stints is a two-lap event. Everyone needs one service stop. Alexis hands over to Sam during the stop, Jules carries five seconds of starting penalties, and staying out costs a minute. Tsukuba Sprint starts you third against three named riders. Club Trophy puts six bikes on the grid and carries the scores from Tsukuba to a timed final at Laguna Seca. The optional [TV Timing](../examples/mods/tv_timing) overlay shows the names and gaps in all three games.

The engines apply these settings only to supported single-player events. A lobby's HUD permission never enables them for an online race. Online, local split screen, practice, license tests and normal career events do not acquire rules from a nearby file. Installing an event makes it selectable. It has no effect on the other entries in a hall.

## File layout

All three games read the [custom event format](MODDING.md). Add `game = gt3`, `game = gt4` or `game = tt` to `[event]` to target one game. Without this field the two GT games use the original event loaders. TT only loads files explicitly marked `tt`. Match the labels to the player's disc. Keep files small and start with one round.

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
tire_wear_scale = 2x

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

- `cars` counts opponents. `grid = listed` takes the opponent pool in file order. All three games repeat the list if it is shorter than the grid. `place` is your starting place, with `1` on pole and `last` the default. In a championship the series can set later starting positions from the standings.
- `tire_wear_scale` and `fuel_usage_scale` take `1x`, `2x` or `4x`. They turn tire wear or fuel use on and multiply its rate. Omit them, or use `default`, for the race's own rule. Fuel use exists only in GT4. A player's own game-wide wear or fuel choice comes first.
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

### What counts as a corner?

**A bend can count even if the driver only feathers the throttle.** In GT3, the AI uses the racing line to plan its speed. Each control point marks the start of a straight or a curved segment (an arc). For an arc, the AI uses the radius, grip and banking to calculate a target speed. Braking or lifting is a response to that plan. Neither tells you for sure where an arc starts.

To check the [GT3 track data](formats/course.md#ai-lines-slot-31), look at the first byte of each control point's `flags` on the line you're interested in. A value of `0` starts a straight and `1` starts an arc. A single turn can contain several arcs.

### Choosing where a rule applies

You choose the section by distance from the timing line. The number in `corner1` identifies your rule. You can use it for Turn 7, several bends together or even the straight leading into a turn. You don't need to look up any track data to set the boundaries.

For example, drive or ride a lap and note the distance before the usual braking point and again at the exit. A [race overlay](OVERLAYS.md#race-and-standings) can show approximate metres using `entry.progress * frame.track_length`. If the approach starts at 300 m and the exit is at 500 m, use this section for race 1.

```ini
[race1.corner1]
from_m = 300
to_m = 500
speed_pct = 95
brake_pct = 110
```

From 300 m up to but excluding 500 m, the rule scales the computer drivers' target corner speed to 95% and their planned braking distance to 110%. In GT3 the driver can already be planning for the next arc while on the straight. Include the approach so the rule takes effect before that braking decision. A driver who can take the bend flat out may still have no reason to brake.

Use `corner1` through `corner256`. Each section needs at least one driving key and two different whole-metre endpoints from 0 to 1,000,000. The range includes `from_m` and excludes `to_m`. A higher start than end crosses the timing line. For example, on a 4,000 m circuit, `from_m = 3900` and `to_m = 100` cover the last and first 100 m of the lap.

Omit `car` to affect all computer drivers in that section. Otherwise supply a one-based entry number. The engine takes the race settings first, then the car, then its relief settings after service, then matching corners in numeric order. A later section replaces only the keys it names. Percentages do not multiply together.

## Portable events

The same sections and entry numbers work in all three games. Start with a full circuit, one to five opponents and explicit values for `cars`, `grid` and `place`. Replace the game, course and vehicle labels for the target disc. The five computer driving controls, names, classes, ballast and time penalties need no translation. Keep the player as `car1` even when a championship moves them to another place.

| Feature | GT3R | GT4R | TT |
| --- | --- | --- | --- |
| Listed or drawn grids, starting place, laps, tire wear and timed races | Yes | Yes | Yes |
| Tire wear scale | Yes | Yes | Unavailable |
| Fuel usage scale | Unavailable | In races with fuel | Unavailable |
| Championships and custom points | Yes | Yes | Yes, in the Event creator |
| Required service stops and relief profiles | Tire service | Pit service | Unavailable |
| Adjustable fuel rate | Unavailable | In races with fuel | Unavailable |

### Tourist Trophy

Use `game = tt`. [Tsukuba Sprint](../examples/mods/tt_sprint/events/sprint.ini) shows a standalone race and [Club Trophy](../examples/mods/tt_trophy/events/trophy.ini) shows a championship. These events use TT's bikes and courses, separate from Tourist Trophy mode and its rewards.

- Give a bike label or model in `opponents`. Append a zero-based paint number, for example `ttya0030:0`. Paint 0 is the default. Use `[entry]` with `allowed` to list eligible player bikes. Leave it out to allow any bike.
- TT supports up to five opponents. A drawn field shuffles the pool when you open the creator. A listed field follows file order. Both reuse entries as needed. With no `cars` key the initial field uses the size of the pool up to five. Use `cars = 0` for a solo ride outside a championship.
- Use `laps` or `time_limit` in minutes. The latter takes priority and the leader finishes at the first lap crossing after time expires. Use `start = standing` or `rolling`. Set `tire_wear` to `on` for normal wear or `off` for none. Omit it to use the player's wear option. Set `catch_up` to `on` for TT's weak boost or `off` to disable it. Omit it for the normal pace rules.
- Use `championship = yes` with one `[field]` for all rounds. The player keeps their chosen bike and the same opponents. After round one, points determine the grid, with the latest finishing order breaking ties. Use `points = 15, 10, 7, 5, 3, 1` to supply a table. Omitted places score zero. Omitting the table gives TT's 10, 6, 4, 3, 2, 1. Each round has its own rules. Repeat names and settings that should carry over.
- A championship lasts for the current Event creator session. Leaving the championship discards its standings. A standalone ride can be suspended. A replay shows a single round and cannot change points. With `championship = no`, the rounds are separate choices.
- TT requires full circuits and has no pit service. It rejects section races, required stops, rider changes, refueling and GT-specific vehicle eligibility or skill presets. Use the shared `rules`, `carK` and `cornerJ` settings for rider behavior. GT hall and reward fields have no effect in TT.

## Recordings and troubleshooting

The host captures rule values for the event and records them with the replay or supported suspend data. A replay still needs its normal disc and any required vehicle or course mods. Use a build that understands the event format. A recording made with the new settings may require a newer player. Older ordinary recordings keep their original defaults. The simulation never reads Lua state to reproduce a race.

When testing, run a baseline with the same field and no rule sections. Then change one setting and compare order, lap times and stop count using [Race Report](../examples/mods/race_report). Check the mod's status page and the game log for rejected fields, courses or vehicle labels. If the problem follows one event, include its INI, game revision, disc release and reproduction steps in the report to the mod author.
