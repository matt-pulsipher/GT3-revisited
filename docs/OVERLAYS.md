# Lua overlays

An overlay is an optional mod that draws over the game. The same HUD mod works in GT3 Revisited, GT4 Revisited and TT Revisited. GT4 also offers an overlay on its enlarged Engine Curve graph.

## Try an example

Copy a folder from [examples/mods](../examples/mods) into the game's `mods` directory, or zip the folder and install it through **Mods**.

- [Shift Gauge](../examples/mods/shift_gauge) shows the current RPM and lights up near the redline.
- [Proximity Radar](../examples/mods/proximity_radar) shows nearby vehicles. Start a race with opponents.
- [Lap Delta](../examples/mods/lap_delta) estimates a live gap from sampled lap progress. It needs a full uninterrupted lap in this run before it can compare times.
- [Engine Curve Peaks](../examples/mods/engine_peaks) labels the highest plotted power and torque samples on GT4's Engine Curve popup. The catalog may quote a different RPM.

**Only allow scripts from authors you trust.** Installing or enabling a mod leaves its Lua script off until you allow it. Keep the mod enabled and open its settings.

- In GT3R, select the mod and choose **Overlay**. On a controller press Right, then Cross.
- In GT4R or TT, open **Settings → Mods** and open the mod's page.

Turn on **Run Lua overlay**. The script's own controls are on that page. Approval belongs to this disc, folder and script contents. A changed script needs approval again. Reopen the game after editing files. Switching off the whole mod stops both the overlay and any other content in the mod.

If a script fails, the game discards its drawing for that frame, stops that script and reports the error on the mod's page and in the log. Other overlays can keep drawing. The error stays visible when the game rescans your mods. Toggle the script off and on to retry it, or restart the game. For a display issue, first try disabling the mod. Report issues with a specific script to its author. For an engine issue include the game version, disc, log and a minimal example.

## Online races

The host sets **HUD overlays** under **Race rules** in the lobby. Everyone can see the policy. Ask ready guests to unready before changing it. The game remembers your own hosting preference. Joining another room leaves it alone.

| Host policy | What an approved HUD script can use |
| --- | --- |
| **Off** (default) | No HUD script runs. Compatible hosts that predate this rule also use Off. |
| **Player only** | The player's instruments, race position, timing and lap progress. Shift Gauge and Lap Delta work. The opponents table is empty. |
| **Full** | Player data plus opponent positions, headings and sizes. Proximity Radar can run when vehicles are close. |

A room grants access to data. It never distributes or enables scripts. Each player still installs and approves their own mods. The policy applies to all Lua HUD scripts, independent of car or bike rules. It stays fixed for the race and access ends if the connection is lost. The game keeps menu overlays off while connected.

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

Up to 16 `[settings.key]` sections produce controls in file order. Labels are at most 64 bytes. A `toggle` uses `on` or `off` and yields a boolean. A `slider` uses whole numbers in the range −100000 to 100000. Supply `min`, `max`, `default` and optionally `step` (default 1). Both the default and maximum must lie on the steps. There can be at most 201 values. Saved values that no longer fit revert to the default.

## API 1

The global `game` is `"gt3r"`, `"gt4r"` or `"ttr"`. The `settings` table holds the mod's values. Each overlay runs in its own Lua state. Locals outside the callback persist between draws. A race start or retry clears HUD state. Changing an overlay's settings resets that overlay. A rescan preserves unchanged scripts. The game doesn't save script state in replays, suspended races or careers.

### on_hud(frame)

Called while drawing the live race HUD for one local player, subject to the [online policy](#online-races). Replays, demonstrations, split screen and B-Spec do not run HUD scripts. The callback follows drawing, so use the supplied time for animation. Multiple draws can have the same time. A frame is a copy and changes to it have no effect on the game.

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

Set `type = engine_curve` instead of `hud`. GT4R calls this function once for each visible power or torque curve on the enlarged Engine Curve page when both RPM axis labels are available. Other titles show an incompatibility message for this type.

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

### Runtime limits

The engine builds [Lua 5.5.1](https://www.lua.org/ftp/) from the pinned source archive. The available library functions are `assert`, `error`, `ipairs`, `next`, `pairs`, `select`, `tonumber`, `tostring`, `type` and `math`. Use Lua operators for concatenation and arithmetic. No file, network, OS, module, bytecode loading, coroutine, debug, input or simulation APIs are exposed.

At most eight approved overlays can run at once. The highest-priority ones get the slots. Each gets 64 KiB of source, a 2 MiB Lua heap, up to 1 MiB of allocation growth per callback, and 256 drawing commands with up to 1 KiB of text per draw. Every 1,000 instructions during initialization and each draw, the interpreter checks a limit of 100,000 instructions and, where available, 20 ms of thread CPU time. These are stop limits, not a performance target. Keep per-frame work small and avoid retaining frame tables.
