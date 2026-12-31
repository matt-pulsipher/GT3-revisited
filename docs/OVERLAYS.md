# Lua overlays

An overlay is an optional mod that draws over the game. The same HUD and engine graph mods work in GT3 Revisited, GT4 Revisited and TT Revisited.

## Try an example

Copy a folder from [examples/mods](../examples/mods) into the game's `mods` directory, or zip the folder and install it through **Mods**.

- [Shift Gauge](../examples/mods/shift_gauge) shows the current RPM and lights up near the redline.
- [Shift Point](../examples/mods/shift_point) times its shift lights by the car's own torque curve and gear ratios, tuning parts included.
- [Course Map](../examples/mods/course_map) draws a map with the sector lines and the pit entry, and counts down the last metres to it.
- [Proximity Radar](../examples/mods/proximity_radar) shows nearby vehicles. Start a race with opponents.
- [TV Timing](../examples/mods/tv_timing) shows a running order and gaps. The highlighted row follows the camera.
- [Race Director](../examples/mods/race_director) follows close battles in offline TV views.
- [Sense of Speed](../examples/mods/sense_of_speed) widens the driving views as the car speeds up. The design is Akbarlosers'.
- [Car Framing](../examples/mods/car_framing) widens trackside replay shots just enough to keep the whole car in view. The design is Alexun78's.
- [Collision Sparks](../examples/mods/collision_sparks) adds sparks when GT4 cars hit hard or scrape against other cars or walls.
- [Race Radio](../examples/mods/race_radio) speaks at the start, on low fuel, on the last lap and for a podium, and writes the message in the player's language. Its voice is synthetic.
- [Racing Modification](https://github.com/matt-pulsipher/GT4-revisited/tree/master/examples/mods/racing_modification) adds an option to GT4's GT Auto that turns some road cars into their racing versions.
- [Race Report](../examples/mods/race_report) exports the last offline result.
- [Lap Delta](../examples/mods/lap_delta) estimates a live gap from sampled lap progress. It needs a full uninterrupted lap in this run before it can compare times.
- [Section Times](../examples/mods/section_times) lists the game's section times against your best lap of the race. In a license test it shows the time left for each medal.
- [Engine Curve Peaks](../examples/mods/engine_peaks) labels the highest plotted power and torque samples in each vehicle database and on GT4's enlarged Engine Curve graph. The catalog may quote a different RPM.

**Only turn on mods from authors you trust.** These mods run code. Installing a ZIP leaves that code off.

- In GT3R, select the mod in **Mods** and choose **Settings**. Press Cross for a standalone display mod, or Right then Cross for a pack with other content.
- In GT4R or TT, open **Settings → Mods**, select the mod and choose **Mod settings**.

Turn on the named permission switch and choose **Save changes**. You can also open this editor from Browse Mods. Resetting options leaves permissions alone.

| Example | Switch |
| --- | --- |
| TV Timing, Proximity Radar, Lap Delta, Section Times, Shift Gauge, Shift Point, Course Map, Race Radio | Show during races |
| Engine Curve Peaks | Show on Engine Curve |
| Race Director, Sense of Speed, Car Framing | Allow camera changes |
| Race Report | Save race results |
| Collision Sparks (GT4) | Allow particle effects |
| Racing Modification (GT4) | Allow GT Auto changes |
| A mod that requests camera changes and reports | Allow camera changes and save results |
| A mod that requests GT Auto, camera changes and reports | Allow GT Auto, cameras and results |

One switch allows everything the mod requests. Its name and the text beside it list each permission.

A mod with other content, such as cars or events, has a separate **Enable** or **Status** control. You can use that content while leaving the optional feature off. Turning off the whole pack stops both.

Approval belongs to this disc, folder and script contents. Changing the script, moving to API 2 or changing the director, camera, effects, gtauto or results permissions requires fresh approval. Reopen the game after editing files.

If a script fails, the game discards its drawing for that frame, stops that script and reports the error on the mod's page and in the log. Other overlays can keep drawing. The error stays visible when the game rescans your mods. Toggle the script off and on to retry it, or restart the game. For a display issue, first try disabling the mod. Report issues with a specific script to its author. For an engine issue include the game version, disc, log and a minimal example.

## Online races

The host sets **Race display mods** under **Race rules** in the lobby. Everyone can see the policy. Ask ready guests to unready before changing it. The game remembers your own hosting preference. Joining another room leaves it alone.

| Host policy | What an approved HUD script can use |
| --- | --- |
| **Off** (default) | No HUD script runs. Compatible hosts that predate this rule also use Off. |
| **Player only** | The player's instruments, race position, timing and lap progress. Shift Gauge and Lap Delta work. The opponents table is empty. API 2 returns only the local entry with ID 1, without gaps, passing events or other entry IDs. |
| **Full** | Opponent data, running order, telemetry and events. Proximity Radar and TV Timing can use the full field. |

A room grants access to data. It never distributes or enables scripts. Each player still installs and approves their own mods. The policy applies to all Lua HUD scripts, independent of car or bike rules. It stays fixed for the race and access ends if the connection is lost. The game keeps menu overlays off while connected. Even Full keeps camera direction, camera lens changes, contact effects, GT Auto options, results export and event rules disabled online.

This rule governs the shared overlay API. It cannot control a separate radar built into a custom game client.

## Make a HUD mod

Create `mods/my_gauge/mod.ini` with the following contents.

```ini
[mod]
name = My gauge
version = 1.0
author = Example
description = Displays the engine speed.

[extension]
api = 1
type = hud
script = main.lua

[settings.size]
label = Text size
type = slider
min = 10
max = 24
step = 2
default = 14

[settings.units]
label = Show units
type = toggle
default = on
```

Save this as `mods/my_gauge/main.lua` and enable it as above.

```lua
function on_hud(frame)
    local x, y = hud.anchor("bottom_left", 75, -117)
    local rpm = math.floor(frame.rpm + .5)
    local text = rpm .. (settings.units and " RPM" or "")
    draw.text(x, y, text, "#ffffff", settings.size)
end
```

A mod has one entry script, a UTF-8 Lua source file in the same folder as `mod.ini`. The filename before `.lua` and each setting key use 1–48 ASCII letters, digits, underscores or hyphens. The filename defaults to `main.lua`. Use Lua bracket syntax for keys that are not Lua identifiers. Set `discs` in `[mod]` to limit a mod to particular releases as in the [modding guide](MODDING.md#layout).

Both API versions use the same [mod settings](MODDING.md#author-defined-settings)
as shaders and content rules. Up to 32 `[settings.key]` sections produce
controls in file order. Use a boolean for a toggle, a number for a slider and
the selected name for a single choice. For example, [Shift Gauge](../examples/mods/shift_gauge)
uses `settings.lights`, `settings.scale` and `settings.units == "Percent"`.
An omitted slider step is 1. Whole values are Lua integers. Use the bracket
form for keys such as `settings["show-rpm"]`. `[settings.requires]` holds
content rules and never appears in Lua.

Only the mod's declared options reach its Lua state. Writing to the table
has no effect on disk, other mods or permissions. The editor saves `value`
in the same section of `mod.ini`, shared across discs in the active profile.
A missing value means the author's default. The earlier experimental
per-disc `value.*` entries in the game configuration are ignored. Script
approval stays in the per-disc configuration.

Use [API 2](#api-2-for-race-broadcasts) for timing towers, race events, images, offline directors, cameras, contact effects or reports. Existing API 1 HUDs keep their original driving-only callback.

## API 1

The global `game` is `"gt3r"`, `"gt4r"` or `"ttr"`. The global `language` is the language the player chose in the game: `"en"`, `"es"`, `"fr"`, `"de"`, `"it"`, `"pt"`, `"ja"`, `"ko"` or `"zh"`. A script starts again when it changes. The `settings` table holds the mod's values. Each overlay runs in its own Lua state. Locals outside the callback persist between draws. A race start or retry clears HUD state. Changing an overlay's settings resets that overlay. A rescan preserves unchanged scripts. The game doesn't save script state in replays, suspended races or careers.

### on_hud(frame)

Called while drawing the live race HUD for one local player, subject to the [online policy](#online-races). API 1 HUDs skip replays, demonstrations, split screen and B-Spec. The callback follows drawing, so use the supplied time for animation. Multiple draws can have the same time. A frame is a copy and changes to it have no effect on the game.

| Field | Meaning |
| --- | --- |
| `width`, `height` | HUD drawing area in logical units, with the origin at the upper left. Width varies with aspect ratio. |
| `online` | True during an online race. |
| `opponents_available` | False in a **Player only** room. When true, an empty `opponents` table means there are no opponents to show. |
| `time` | Simulation time in seconds. The origin depends on the game. |
| `speed`, `rpm`, `redline`, `gear` | Speed in metres per second, engine speed and redline in RPM, current gear. |
| `throttle`, `brake` | Pedal or lever values from 0 to 1. TT reports the front brake. |
| `onboard` | Whether the current view uses the vehicle's onboard instruments. |
| `lap`, `position` | Displayed lap and race position, starting at 1 during a race. May be zero before the start or without standings. |
| `progress` | Approximate fraction of the lap, when available. |
| `lap_time`, `best_lap` | Current and best lap in seconds, omitted when unavailable. |
| `player` | Table with vehicle `width` and `length` in metres. |
| `opponents` | Array of other vehicles, excluding time trial ghosts. Online races omit retired players and include racers with temporarily disabled collisions. Each entry has `width`, `length`, `right`, `forward`, `distance` in metres and `relative_heading` in radians. Positive angles turn clockwise on the display. |

For a top-down view use `x + car.right * scale` and `y - car.forward * scale`. Distance is between vehicle reference positions in the ground plane, so it can include vehicles above or below the player at a crossing.

### on_engine_curve(graph)

Set `type = engine_curve` instead of `hud`. Each game calls this function once per visible power or torque series. Open the **Power** tab in the car database or scroll to the graph on the TT bike spec sheet. GT4R also calls it on the enlarged Engine Curve page when both RPM axis labels are available.

`graph.kind` is `"power"` or `"torque"`. The graph has `width`, `height`, `color`, `min_rpm`, `max_rpm` and a `points` array. Each point's `x` and `y` are fractions measured from the bottom left. Draw at `point.x * graph.width`, `(1 - point.y) * graph.height`. RPM is `graph.min_rpm + point.x * (graph.max_rpm - graph.min_rpm)`. Use the plotted points for the current setup. No menu or garage objects are exposed.

### Drawing

Coordinates increase to the right and down. Colors are `"#RRGGBB"`, `"#RRGGBBAA"` or packed integers `0xRRGGBBAA`, with opaque white as the default. Commands draw in order. Higher priority mods draw last.

| Call | Effect |
| --- | --- |
| `hud.anchor(name, dx, dy)` | Returns x and y in a HUD callback. Use `top_left`, `top_center`, `top_right`, `left`, `center`, `right`, `bottom_left`, `bottom_center` or `bottom_right`. Offsets default to zero. |
| `draw.line(x1,y1,x2,y2,color,thickness)` | Line segment. Thickness defaults to 1. |
| `draw.rect(x,y,width,height,color)` | Filled rectangle, upper left at x,y. |
| `draw.circle(x,y,radius,color)` | Filled disk centered at x,y. |
| `draw.text(x,y,text,color,size)` | Centered text, up to 96 bytes. Size is 4–64, default 12. |
| `draw.sprite(name,x,y,width,height,angle,color)` | A centered vehicle pointing up, rotated clockwise in radians. Use `"vehicle"` for a simple marker. `"gt4.tire_diagram_car"` uses GT4's tire display picture from the player's disc in a race, falling back to the marker elsewhere. |

## API 2 for race broadcasts

Set `api = 2` and `type = hud`. Keep `on_hud(frame)` and the drawing calls above. A HUD can now run during single-view driving, watched races such as GT4 B-Spec and supported replays. The game can suspend callbacks while the HUD is off, a menu covers it or a replay seeks. Split screen has no broadcast callback. Treat a frame as a read-only snapshot. The engine steps the race even when the mod draws nothing.

To get started, try [TV Timing](../examples/mods/tv_timing). Here is a smaller overlay that replaces the position display with the leader's name.

```ini
[mod]
name = Leader

[extension]
api = 2
type = hud
```

```lua
function on_hud(f)
    if not f.opponents_available or not f.started then return end
    local leader = f.standings[1]
    if not leader then return end
    hud.hide("order")
    local x, y = hud.anchor("top_left", 14, 17)
    draw.rect(x, y, 180, 19, 0x0a1423ee)
    local name = leader.driver or leader.name or leader.label or "Leader"
    draw.text(x+5, y+9.5, "1  "..name, 0xffffffff, 11, 170)
end
```

### Race and standings

Time is in seconds, distance in metres and speed in metres per second. Entry numbers are one-based. Use `id` to follow a competitor and `position` to place a row. A driver change keeps the same entry. A missing field is `nil`. A replay or an older build of a game can have less detail than a live race.

| Extra frame fields | Meaning |
| --- | --- |
| `mode`, `course` | `"drive"`, `"watch"` or `"replay"`, and the course label when available. |
| `started`, `complete`, `elapsed` | Race start, local finish and the race clock. The clock can run backwards on a replay seek. |
| `track_length`, `total_laps` | Circuit length and scheduled laps. Zero means unavailable or open-ended. |
| `time_limit` | Scheduled race duration in seconds. Zero means no timed finish. For a countdown use `math.max(0, math.ceil(frame.time_limit - frame.elapsed))`. The race can continue until a finish-line crossing. |
| `position_final` | True once the finished player cannot move down any more: their time, event penalties included, has passed, and every car still running is ranked behind them with fewer laps. It can stay false until the results. Always false online, where finish times arrive from other machines. |
| `focus` | ID of the followed entry. This can change between cuts. |
| `standings` | Entries in race order. Retired online players can disappear. `player.id` and `opponents[i].id` also identify entries when available. |
| `session` | What the player is driving, its targets and the player's live marks. See below. |
| `events` | Ordered changes since the previous HUD draw. See below. |
| `can_direct`, `cameras` | Whether this script can request a cut now, and the size of the course camera table. |

| Fields in `f.session` | Meaning |
| --- | --- |
| `kind` | `"race"`, `"license"`, `"mission"` (GT4), `"challenge"` (TT), `"time_trial"`, `"free_run"`, `"practice"` (free practice and qualifying), `"machine_test"`, or `"unknown"` when the game doesn't tell. |
| `targets` | Table with the `gold`, `silver` and `bronze` times in seconds, as on the disc. Nil when the event has none, and a medal without a time is nil. |
| `cones`, `cones_total` | Cones knocked down so far and the number asked for, in the GT4 tests that count them. Nil elsewhere. `cones` is nil in a replay. |
| `sections` | Timed parts of a lap, one more than the course's split points. Nil when the game times no sections here: a course without split points, a mission, a GT4 test with other cars unless it is a pace car test, a machine test, or a TT test without split notices. |
| `wrong_way` | True while the game shows its wrong-way sign to the player. False in replays. |
| `penalty_left` | Whole seconds of slowdown the player still has to serve in GT4, 0 when there is none. Nil in GT3, TT and replays. This is unrelated to `penalty_s` in the standings, which is time added to the result. |

| Fields in `f.standings[i]` | Meaning |
| --- | --- |
| `id`, `position`, `player` | Stable entry ID, current place, and whether this is the local player. |
| `label`, `name`, `driver`, `class` | Vehicle label, short name, driver name and category when supplied. Prefer `driver or name or label`. |
| `lap`, `laps`, `finished` | Current lap, completed laps, finish flag. The current lap stays at the last completed lap after finishing. |
| `lap_time`, `last_lap`, `best_lap`, `finish_time` | Available lap clocks and classified time, including any event time penalty. |
| `speed`, `distance`, `progress` | Speed, race distance across laps and fractional progress around this lap. |
| `gap`, `interval`, `gap_m`, `interval_m` | Time behind the leader or the car ahead, and the respective distances. |
| `in_pits`, `stops`, `required_stops` | Presence in pit lane, service count and the event's minimum for this entry. |
| `tire_front`, `tire_rear`, `tires` | Fitted compounds and remaining wear indicated by the game, 1 fresh to 0 worn. Cars use front left, front right, rear left, rear right. TT uses front, rear. Wear depends on race settings. |
| `fuel`, `capacity` | Fuel and tank size in litres when GT4 counts fuel. GT3 and TT omit them. |
| `off_track`, `contact` | Off-course flag and, on impact, `"vehicle"` or `"scenery"`. |
| `ballast_kg`, `penalty_s` | Event ballast requested and time added so far. Both default to zero. |
| `shots` | IDs of up to 64 trackside shots covering this car now. Can be empty. |

The live gap estimates when the other entry crossed the same point. It interpolates between recent samples at roughly five-metre spacing, keeping up to 4,096 samples per entry. It needs history, so use a placeholder for a missing gap after starting or seeking. When both cars finish the gap uses their classified times. A distance or time can be unavailable after an order change. Avoid assuming the order of a table from a previous draw.

### Events

Each element in `f.events` has `type` and `time`. Entry events add `id`. A draw delivers up to 256 changes to every running broadcast script and clears the queue. A seek, restart or change of mode resets the comparison history. Read standings for the current state even if you didn't see the original event.

| `type` | When it appears |
| --- | --- |
| `start` | The race starts. No entry ID. |
| `lap` | An entry completes a lap. `lap` is the completed number, `lap_time` the recorded time if available. |
| `section` | The game times an entry at a split point. `section` counts from 1, `lap` is the lap being driven and `lap_time` the time since the line, to the millisecond the game shows. |
| `pass` | Two continuing entries exchange order. `id` moves ahead of `other`. This can include a pit-lane position change. |
| `contact` | A new impact is observed. `other` identifies the second entry when known. |
| `off_track` | An entry leaves the track. |
| `pit_in`, `service`, `pit_out` | Pit entry, a counted stop, and exit. |
| `driver_change`, `penalty` | A replacement takes over or the time penalty increases. Read the updated row for its value. |
| `finish` | The entry finishes. A later arrival can change its classified place; for the player, wait for `position_final`. |

### The player's finish

GT4's results take the race display's place as the player crosses the line, and HUDs go with it. Every API 2 HUD still gets the player's `finish` event: in a live race `on_hud` runs for it once, even when nothing it draws is shown. `sound.play` works in that call, and the sounds play out under the results. Nothing is drawn, hidden or cut by it.

A HUD with captions can ask to stay:

```ini
[extension]
api = 2
type = hud
after_finish = on
```

It then keeps running and drawing for three seconds under the results and fades out. This gives no extra access, so it doesn't change the approval. GT3R already keeps API 2 HUDs running after the finish. Replays have no extra call, and license tests end their HUDs as before.

### The player's car

`f.car` describes the player's own car as set up for this race, with its tuning parts, settings and any changes a mod made. It is there in GT3R and GT4R while `rpm` and `gear` are that car's: when driving, and in B-Spec until you select another car. It is `nil` in replays. Opponents' cars are never described.

| Fields of `f.car` | Meaning |
| --- | --- |
| `mass` | Kilograms with the driver and any ballast, without fuel. It is more than the weight on the menus. |
| `idle`, `rev_limit` | Idle speed and the limiter in RPM. |
| `upshift` | The RPM at which the automatic gearbox changes up. It is one value from the car's data, often the redline, and not a calculated best shift point. |
| `torque` | Array of `{ rpm, torque }` at full throttle, in newton metres, every 100 RPM up to the limiter. A turbocharged engine's is at full boost. An event's power limit is included. Engine wear and old oil are not. |
| `turbo` | Whether it has a turbocharger. |
| `gearbox` | `"stepped"`, `"stepless"` or `"single"`. |
| `ratios` | Engine turns for each wheel turn, final drive included, from first gear. `#f.car.ratios` is the number of gears. A stepless gearbox moves between the first and the last value. |
| `reverse` | The same for reverse. |

The game passes the same table on every draw of a race. Compare it with the one you kept (`f.car ~= known`) to do slow calculations once.

The table is your script's own copy. Changing it never changes the car or what other mods see, but the change stays in your copy: a gear ratio you edit is still edited on the next draw. Copy the values you want to alter into a table of your own. Each race, restarts included, starts the script again with a new table of the car as it is set up then.

These frame fields come and go with `f.car`:

| Field | Meaning |
| --- | --- |
| `clutch_closed` | False while the clutch is open or slipping, as in a gear change. |
| `tcs`, `asm` | Traction control and stability management: `"off"`, `"on"` or `"active"`. |
| `boost` | The boost gauge's pressure over the atmosphere's in kgf/cm² (about 1 bar), for a turbocharged car. |
| `suggested_gear` | GT4R: the gear the game suggests for the corner ahead, when it shows one. |
| `nitrous` | GT4R: the share of nitrous left, from 1 to 0. |
| `lateral_g` | GT4R: the G meter's value. Positive pushes the driver to the right. |

`f.gauges` tells which stock instruments GT4R draws, so a mod can fit around them: `"dials"`, `"compact"` or `"hybrid"`. It follows the gauge setting of GT4 Spec II, which `onboard` does not.

### The course

`f.course_data` describes the course as this race runs it, in GT3R and GT4R, driving, watching and in replays. It holds nothing about the other cars, so a **Player only** room has it too. Like `f.car` it is one table for the whole race and your script's own copy. A field is `nil` when the game does not know it, and the whole table is `nil` on a course without distances, such as a skid pad.

Every distance is in metres along the lap, from the start line in the direction of the race. The player is at `f.progress * f.track_length`. A reversed course has distances of its own, already the right way round.

| Fields of `f.course_data` | Meaning |
| --- | --- |
| `loop` | True when the end of the road joins its start. False for a road from one place to another. |
| `sectors` | Array of the lines between sectors, where the game takes its section times. The last sector ends at the finish line and is not in the array. |
| `pit` | `{ entry, exit }`, on a course with a pit lane. The game takes over a car in the lane at `entry` and gives the player his car back at `exit`. The lane leaves the road before `entry`, so call early. `exit` is usually past the start line and then the smaller number. |
| `start`, `finish` | Where a race over a part of the road starts and ends, such as a license test or an event from place to place. |
| `line` | Array of `{ x, y, z, width }` along the middle of the road, pit lane left out. `y` is the height. Seen from above, draw `x` to the right and `z` down. `width` is the paved width there and can include a paved run-off. |
| `line_start`, `line_step` | `line[i]` is at the distance `line_start + (i-1) * line_step`. The step is 10 metres, or more on a course too long for 1,000 points. On a loop the last point joins the first. At most it takes about 200 KiB of your script's memory. |

There are no corner markers. The games only keep the arcs of the computer drivers' lines, which do not match the corners one to one.

To count down to a place, take the remainder by the lap's length. Lua's `%` is never negative here, so a pit lane just past the start line is still 200 metres ahead when you are 150 metres short of the line.

```lua
function on_hud(f)
    local c = f.course_data
    if not c or not c.pit or not f.progress then return end
    local left = c.pit.entry - f.progress * f.track_length
    if c.loop then left = left % f.track_length end
    if left > 0 and left < 300 then
        draw.text(f.width/2, 80, "BOX IN " .. math.ceil(left) .. " METRES")
    end
end
```

[Course Map](../examples/mods/course_map) draws the line as a map with the sectors and the pit entry on it.

Section times are cumulative, like the game's own T1 and T2. The last section ends at the line, so it has no `section` event: its time is the `lap` event's `lap_time` minus the last `section` event's. In a GT3 license test of several laps the times run from the start of the test. A car that reverses over a split point and crosses it again is timed again. After a rewind or a seek the crossings ahead come again, so drop the current lap's times when `elapsed` goes back. [Section Times](../examples/mods/section_times) is a complete example.

### Drawing over the stock HUD

Use `hud.hide("order")`, `hud.hide("lap")`, `hud.hide("timing")`, `hud.hide("map")` or `hud.hide("meters")` on each draw where you supply a replacement. `order` covers the position display. `timing` includes the lap display on GT4 and TT. Menus, race controls and network messages remain available. All successful scripts' requests apply together for that frame. An error discards that script's commands and requests for the frame.

`draw.text(x,y,text,color,size,width,align)` puts a text box of the given width (1–4096) at the left edge `x` with vertical center `y`. `align` ranges from 0 at the left (default) to 1 at the right. Omit width for the original centered text.

Put your PNGs beside `mod.ini` and register them by name. Each name and filename stem uses the same characters as a settings key. Use up to 16 files of at most 4 MiB each, with dimensions up to 1024 × 1024 and a combined limit of 1,048,576 pixels.

```ini
[images]
flag = flag.png
```

Call `draw.image("flag",x,y,width,height,color)` using the upper left corner and optional tint. The engine loads these files when enabling the mod. The script has no file handle or path lookup.

### Sounds

Put MP3, Ogg Vorbis or WAV files beside `mod.ini` and register them by name, up to 512. The table `sound` exists only in a mod with `[sounds]`. GT3R and GT4R play them.

```ini
[sounds]
box_en = box_en.mp3
box_es = box_es.mp3
```

| Call | Effect |
| --- | --- |
| `sound.play(name, volume)` | Asks for a sound. `volume` is 0 to 1 and defaults to 1. False when it won't be heard. |
| `sound.play({name, ...}, volume)` | Asks for a phrase of 1 to 16 files, taken or refused whole. |
| `sound.busy()` | True while a sound of this mod plays or waits for its turn. |
| `sound.clear()` | Drops this mod’s unstarted phrases, including earlier requests this draw. A phrase already playing finishes. |
| `sound.stop()` | Ends what this mod plays and drops what it has waiting. |

All mods share one voice and sounds play one at a time. Nothing comes between the files of a phrase, and mods with several phrases waiting take turns. A mod can have 16 files waiting besides the one playing. `sound.play` returns false when there is no room, when the game doesn't play sounds or when the player turned off **Play sounds** in the mod's settings. Another mod may be speaking while `sound.busy()` is false; the sound then waits its turn. The game mixes each file to mono, plays at most 30 seconds of it and applies the player's sound effects volume. A script error discards that draw's requests. A restart stops everything. Sounds already asked for go on under the results.

```lua
local said = false
function on_hud(f)
    local me
    for _, e in ipairs(f.standings) do if e.player then me = e end end
    if me and me.fuel and me.fuel < 5 and not said and not sound.busy() then
        said = sound.play(language == "es" and "box_es" or "box_en")
    end
end
```

### Offline camera direction

Add `director = on` in `[extension]` to request camera access. The player sees this permission before allowing the script. In supported offline TV views and replays, `hud.cut(id)` follows an entry with the game's own shot selection. Pass one of this entry's current `shots` as the second argument to request that camera. Zero selects the automatic camera. Choose again from the current frame when the car moves.

```lua
local next_cut, previous = 0, -1
function on_hud(f)
    if f.elapsed < previous then next_cut = 0 end
    previous = f.elapsed
    if not f.started or not f.can_direct or f.elapsed < next_cut then return end
    local leader = f.standings[1]
    if leader and hud.cut(leader.id, leader.shots[1] or 0) then
        next_cut = f.elapsed + 7
    end
end
```

The return value tells you whether the host accepted the request. The last valid request in draw order wins. The player can take over with the game's camera controls. Check `can_direct` on every draw. Driving, an online session, a manual override or an unavailable shot can prevent a cut. For a working director that follows close pairs see [Race Director](../examples/mods/race_director).

### Offline results

Add `results = on` in `[extension]` and call `hud.save_results()` during an offline race, as in [Race Report](../examples/mods/race_report). A true result arms the export for this race. Request it early, before the results screen covers the HUD. The host writes `race-results.json` in the game's data directory at the local finish and refreshes it as more entries finish. Each race replaces the previous file. Copy it before another finish if you want an archive.

The JSON object has `version` (1), `course`, `elapsed` and `results` in running order. Each result includes the entry ID, position, player and finish flags, vehicle and driver information, class, laps, stops, required stops, ballast and penalty. It includes `finish_time` and `best_lap` when known. `lap_times` contains observed lap times with `null` for missed splits. An entry can remain unfinished when the player exits. Scripts cannot choose the file or its contents. Online races and replays refuse the request.

### Offline camera lens and eye

Add `camera = on` in `[extension]` and define `on_camera(view)`. The game calls it once per picture in offline single-view races, watched races and replays, before it draws. The function can return a table that widens or narrows the lens or moves the eye slightly. It never runs online or in split screen, during the camera editor, photo mode or a benchmark. The change affects only the picture. The simulation, replays and the game's own cameras never see it. `on_hud` is optional for a camera mod. Draw calls inside `on_camera` are ignored.

The player approves this with the same **Allow camera changes** switch as `director = on`. Adding `camera = on` to an approved mod requires fresh approval.

```lua
function on_camera(view)
    if view.mode == "replay" or view.view ~= "chase" then return nil end
    local fast = math.min(1, math.max(0, (view.speed - 10) / 50))
    return {widen = 1 + 0.15 * fast}
end
```

| `view` field | Meaning |
| --- | --- |
| `view` | The view or shot. Driving views: `in_car`, `bumper`, `roof`, `chase`, `far_chase`, `high_chase` and `custom` (the player's own cameras). Shots: `trackside` (a course camera that follows the car), `onboard` (a shot fixed to a car) and `start` (the shots before the start). Anything else is `other`. The views depend on the game. |
| `mode` | `"drive"`, `"watch"` or `"replay"`, as for HUDs. |
| `cut` | True when the view starts again with this picture: the first picture, a new view or shot, another followed entry, a replay seek or rewind, a restart, or the camera jumping to the car. Reset any state the script keeps. |
| `time`, `dt` | The race clock of the picture, and the race seconds since the previous picture. `dt` is 0 at a cut and while the race or replay is paused, larger while it plays fast, and covers all the skipped time at once when several steps pass between two pictures. A script that steps a spring should split a large `dt` or limit it. |
| `fov`, `zoom` | The lens in degrees across the 4:3 picture every screen shows, and the player's zoom on this shot (1 without one), already included in `fov`. |
| `focus` | The ID of the followed entry. |
| `speed`, `accel` | The followed vehicle's speed along its length in metres per second, and its acceleration in m/s² as a table with `forward`, `right` and `up`: the change of its velocity between pictures along its own axes, so a turn pulls `right` or left. `accel` is 0 at a cut and while the motion has not changed for a tenth of a second. |
| `wheels` | The followed car's four wheels in the order front left, front right, rear left, rear right. Each entry has `travel`, the suspension's travel from rest in metres, positive when compressed; `speed`, how fast that travel changes in metres per second, measured between pictures like `accel`; and `ground`, true while the tire touches the ground. `wheels` is nil for a vehicle without these, such as a motorcycle. |
| `distance` | Metres from the eye to the vehicle. |
| `box`, `behind` | The vehicle's bounding box in the 4:3 picture: `left`, `right`, `bottom` and `top`, with −1 at the left and bottom edges and 1 at the right and top. When part of the vehicle is beside or behind the eye, `box` is nil and `behind` is true. |

| Returned field | Effect | Range |
| --- | --- | --- |
| `widen` | Multiplies the tangent of half the lens angle. 1.25 shows a quarter more across, 0.8 narrows it. | 0.125 to 8. The final lens stays between 1 and 120 degrees across the 4:3 width. |
| `right`, `up`, `back` | Moves the eye along the view's own axes in metres. The aim's direction stays. | −0.5 to 0.5 each |

Return nil, or leave out a field, to keep the original value. Values outside the range are clamped. A field that is not a number stops the script. With several camera mods the game multiplies their `widen` values and adds their offsets in priority order, then applies the same limits. Without an approved camera mod every picture is the game's own. Scripts can keep state between pictures, so reset it when `cut` is true. The game passes the same `view` table, with the same `accel`, `box` and `wheels` tables, every time and refills them, so a picture allocates nothing. Copy the values you need to keep rather than the tables. See [Sense of Speed](../examples/mods/sense_of_speed) and [Car Framing](../examples/mods/car_framing).

For event settings that change the simulation, see [Offline event rules](EVENT_RULES.md).

### Offline contact effects (GT4)

Use API 2, `type = hud` and `effects = on` in `[extension]`. Define `on_contact(c)`. The HUD callback is optional.
GT4 calls the function for each impact or continuing scrape in a single-view offline race or a replay with a running
simulation. The callback follows race steps even with the HUD hidden. A replay with only recorded poses has no contact geometry.

- `entry` is the one-based car number. For `kind = "vehicle"`, `other` identifies the second car. For `"scenery"` it is nil.
- `position` (metres), `normal` (toward the first car) and `velocity` (first car at the contact, m/s) are world-space
  tables with `x`, `y` (up) and `z`. The collision outline is horizontal, so the height is estimated.
- `impulse` is the impact impulse in N s. Continuing contact has `held = true` and zero impulse.
  `sliding_speed` measures relative speed along the surface in m/s. Two cars traveling together can have zero slip at high speed.

```lua
function on_contact(c)
    if c.sliding_speed > 8 then
        effects.emit("sparks", {count = 2})
    end
end
```

Only `on_contact` can call `effects.emit`. The supported effect is `"sparks"`. Its options are `count` (default 1, rounded down),
`position` and `velocity` (default to the contact's). Explicit vector components must be finite, within ±1,000,000 m and
±500 m/s respectively. Each step offers up to 64 contacts and accepts up to 32 particles per mod. A script error discards
that mod's requests for the step. Extra sparks share a separate 128-particle pool. When it fills up, new sparks are skipped. Stock sparks,
leaves, physics and photo film data are unchanged.

## Runtime limits

The engine builds [Lua 5.5.1](https://www.lua.org/ftp/) from the pinned source archive. The available library functions are `assert`, `error`, `ipairs`, `next`, `pairs`, `select`, `tonumber`, `tostring`, `type` and `math`. Use Lua operators for concatenation and arithmetic. No file, network, OS, module, bytecode loading, coroutine, debug, input or simulation APIs are exposed.

At most eight approved overlays can run at once. The highest-priority ones get the slots. Each gets 64 KiB of source, a 2 MiB Lua heap, up to 1 MiB of allocation growth per callback, and 256 drawing commands with up to 1 KiB of text per draw. Every 1,000 instructions during initialization, each draw and each batch of contacts, the interpreter checks a limit of 100,000 instructions and, where available, 20 ms of thread CPU time. Keep per-frame work small and avoid retaining frame tables.
