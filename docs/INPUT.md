# Input and controllers

## Model

GT3 was written for the **DualShock 2**: 16 buttons, 12 of them
pressure-sensitive (D-pad, face buttons, L1/R1/L2/R2, each reporting
0–255), two 8-bit analog sticks, and two rumble motors (one on/off, one
variable). The game uses pressure for throttle and brake by default.

The engine always reads a **virtual DualShock 2** per player
(`src/input/virtual_pad.h`). Physical devices are mapped onto it through
*bindings*. So original behaviour is preserved exactly, and any device can
drive any control. In particular, an **analog trigger can drive a
pressure-sensitive button**: the default modern race layout maps the right
trigger to the race's accelerate (Cross pressure) and the left trigger to
brake (Square pressure).

Each player has two such pads, each with its own bindings:

- the **menu pad**: the DualShock 2 itself, used by every menu (and, with the
  `gt3` race layout, by the race too);
- the **race pad**: what the race reads while driving. Its buttons always mean
  what they meant in GT3 (see [Race controls](#race-controls)); the player's
  race layout says which physical inputs drive them.

All devices go through SDL3, which gives native support for Xbox
(360/One/Series), PlayStation (DS4/DualSense), Nintendo Switch Pro and Joy-Con,
8BitDo, Steam Controller/Deck, Android and Apple MFi controllers, plus
generic HID joysticks, wheels and pedals. Devices hot-plug at any time.

## Native features

| Feature | How it is used |
|---|---|
| Rumble | DS2 large motor → low-frequency motor, small motor → high-frequency motor. In races, each player's **Rumble** (Settings → Rumble & FFB, `[playerN] rumble`) picks how the motors run: **GT3 original** (`gt3`) follows GT3's own vibration: each step's level (suspension movement, curbs under the front wheels, the front tires' drive and brake forces, wall hits) on the large motor as GT3 sends it (at most half strength), never the small motor; most controllers play its low levels much stronger than a DualShock 2, so it runs all the time there. **Modern** (`modern`) rumbles for what the car meets on both motors, so it is felt in both grips, with a lean: the body stronger on the large motor (the left grip), the tires on the small one (the right grip), the other motor at 35%, or 70% on a DualSense, whose motors play in separate grips where a split feels like a side. A wall or car hit pulses for 0.25 s by its speed change and off-road holds, leaning left; wheelspin, a slide (the tire squeal) and locked wheels hold, and curbs pulse at a rate that follows the speed, leaning right. **Auto** (`auto`, the default) is Modern on every controller. Each player's **Rumble strength** (`[playerN] rumble_strength`, 0..2, default 100%) scales both motors after shaping (and phone vibration on Android; on a DualSense, before the small motor's boost); 0% silences rumble while leaving trigger effects and wheel force feedback on. Either way, a car the AI drives, as after the finish, does not vibrate |
| Phone vibration (Android, off by default) | `[player1] phone_vibration = on` (Settings → Rumble & FFB → Phone vibration): player 1's rumble on the device's own motor, only while the controls driving them have no rumble motor (built-in handheld controls, touch, a controller without motors). A controller that rumbles keeps it; the phone stays still |
| Impulse triggers (Xbox One/Series) | See Force feedback: the ABS on the brake's trigger, the edge of grip on the throttle's. On Windows only through SDL's RAWINPUT driver (see Xbox controllers) |
| Player LEDs / light bars | Set to the player number |
| Button labels | The UI shows Cross/Circle on PlayStation pads and A/B on Xbox pads |
| Motion sensors | `tilt` source: steer by rolling the controller (DualSense, DS4, Switch Pro, or a phone's own accelerometer on Android and iOS) |
| Wheels and pedals | Raw joystick axes with `pedal` and `invert` options; the wheel layout |
| Keyboard "analog" | `ramp=` smooths digital keys into analog throttle/steering |

## Controller

Each player picks one **Controller** (Settings → Controls, `[playerN]
controller`): **Auto** (`auto`), a connected pad or wheel by name (`controller`
holds part of its name; one that isn't connected stays listed as "(not
connected)"), or **Keyboard only** (`keyboard`; offered only when a keyboard
is connected, never in VR builds). Left/Right changes it; Cross does nothing
there. Auto takes a wheel SDL lists, then one known only by its forces,
otherwise the first free gamepad, otherwise any other joystick (SDL also lists flight sticks and some
keyboards, mice and macro pads as joysticks, so those never take a player's
gamepad); Settings shows it as "Auto: <name>". A controller that drops out and comes
back is its player's again, even if another gamepad stood in for it meanwhile. A device
chosen by name is used whatever its type.

The log says when a controller connects (over USB or Bluetooth, its ids, SDL's driver) and
disconnects.

The kind of device in use picks the buttons; players don't choose a layout:

| Kind | Buttons |
|---|---|
| Gamepad | DualShock 2 layout 1:1 (triggers → L2/R2 pressure); back paddles → R2 / L2 (right up, left down: GT3's shift buttons) |
| Wheel (a device SDL identifies as a wheel, or a joystick SDL has no type for that plays a spring and a constant force, which rumble motors don't: SDL only lists the wheels it knows, and a Simucube 3 reaches the PC as its Link Hub, which isn't listed; issue 134) | Axis 0 steering, axes 1/2 pedals (resting at +1); typical Logitech layout. SDL's own Logitech driver (macOS, Linux, Android) sends a G29's, G27's or G25's pedals as axes 2 gas, 3 brake, 1 clutch; the game reads them as axes 1 gas, 2 brake, 3 clutch, the order Windows gives them, so a binding means the same pedal everywhere. A `pedal` on an axis that has stayed in the middle since it connected reads as nothing there, not half way down (a Simucube's Y axis idles at the centre). Races use GT3's steering-wheel path. A wheel earlier versions took for a joystick gets the joystick's custom bindings, if it has no wheel bindings yet |
| Joystick (any other device SDL doesn't map as a gamepad) | None: nothing is pressed until its inputs are bound in Settings → Controls (saved to `[playerN.joystick.*]`) |
| Keyboard (Keyboard only, or no device connected) | Keyboard only |

VR builds' gamepad layout has B as Triangle (back) and Y as Circle. Every
layout also includes the player's keyboard layout. Player 1's: arrows = D-pad,
W/S = Cross/Square (ramped), A/D = left stick, Enter = Cross, Space = Circle,
Esc/Backspace = Triangle, Q/E = L1/R1, Z/C = L2/R2, F/G = L3/R3, P = Start,
Tab = Select, Home/End = right stick X, Page Up/Page Down = right stick Y (the
race camera's look; they were I/J/K/L before 0.4, now player 2's). Player 2's
keys sit around I / J / K / L, apart from player 1's, so both can share one
keyboard: I/K/J/L = D-pad, O = Cross, U = Triangle, ; = Circle, H = Square,
comma/period = L1/R1, N/M = L2/R2, ' = Start, / = Select. No default key is in
both players' sets. (While driving with the modern layout the keyboard has its
own race keys, below.) On any screen, F11 toggles fullscreen and F12 saves a
screenshot (into `screenshots/` in the save folder chosen in the settings).

In **Photo mode**, the camera uses one race key each for accelerate, brake
and steering left and right (W/S and A/D by default). The other controls
use menu keys. By default Enter saves, V focuses when held and the arrows
operate the camera menu. If movement takes a menu key, the camera uses
another binding for that action or assigns a free key for the shot. The
legend shows the resulting keys. Your saved bindings stay the same.

**Keyboard** (`keyboard = off`, hidden under Keyboard only) stops the keyboard
also driving a player, except player 1 with buttons only the keyboard can
drive (no device connected, custom bindings with only keys, or a wheel SDL
doesn't list on the wheel layout, whose button numbers may not be that wheel's):
their keyboard stays live, so the game can't be left with no way to control it.
Keyboard only always drives the player with the keyboard.

Configs from before the Controller choice used `preset` (`racing`, `classic`,
`wheel`, `keyboard`) and `device`; they are read once: `racing` and `classic`
are the gamepad (with the paddles), `wheel` is Auto (so a wheel is preferred),
`keyboard` is Keyboard only (unless its custom bindings had controller inputs:
then its device stays), and a named `device` stays. `wheel` with a named
`device` also keeps the wheel layout for that device whatever SDL makes of it
(`[playerN] wheel_device`). Custom bindings go by input type: `pad.*` to the
gamepad's set, `joy.*` to the wheel's, keys, mouse buttons and `tilt` to the
keyboard's. The config still carries `preset` and `device` for older builds.

Settings accepts player 1's controls plus the default buttons on every
connected gamepad and any default keys unused by player 1's menu bindings.
For example, if you move W from Cross to D-pad Up, it only moves up. With
player 1's keyboard disabled, all default keys work in Settings.

Other menus use the same fallback when the game can't detect a device with
bindings for both Cross and vertical movement. This can happen on Android
even while a physical keyboard is sending key presses. Races always use each
player's own controls. While capturing a binding, Settings ignores other input.

**Controllers in the background** (desktop; Settings → Controls, `[input]
background`, off by default): controllers, wheels and joysticks keep driving
the game while another window is in front, e.g. one on a second monitor. Off,
they only reach the game while its window is in front, so another app or a
second copy of the game can use the same pad without the game acting on it.
The keyboard and mouse always need the game's window. VR builds always read
their controllers (the headset's window never has the focus).
With it off, a race the player drives pauses when another window takes the
focus (online races go on, without rumble or force feedback until the game is in
front again; presentation §E2). When the game's window has the focus again, each
controller's motors are sent the level they should play now, written to the
controller even if it matches the last one sent, and again 0.1 s later: a stop
sent while the window was away could be lost on Windows, and the pad kept
rumbling after the player came back until the game made it rumble again (issue
200). Wheels and the VR controllers are left alone.

**Xbox controllers** (Windows; Settings → Controls, `[input] xbox_driver`,
`rawinput` by default): SDL reads Xbox pads through its RAWINPUT driver, which
plays their impulse triggers (through Windows.Gaming.Input, once a button has
been pressed). `xinput` reads them through XInput instead, which has no trigger
motors: no impulse triggers, for a pad that misbehaves with Raw Input. SDL takes
the choice when it starts, so a change applies after a restart.

## Remapping in the app

In Settings, choices, switches and sliders change only with Left/Right or a
tap on their arrows, switch or track; Cross never changes a setting (it runs
actions and starts a rebind).

**Settings → Controls** starts with the settings for **all players** (Analog
response, Controllers in the background, Xbox controllers on Windows; Race views
and In-car camera shake are on **Settings → Cameras**, with your own cameras),
then holds the controllers and their bindings, for player 1 and player 2
(split screen) alike: under each player's **Controller**, **Race controls** and
**Keyboard** rows come their bindings, inline:

- **Player N race controls**: the race actions in driving order (Accelerate,
  Brake, Shift up, Shift down, Handbrake, Reverse, Change view, Look back,
  Look left / right, Look ahead / behind, Look left, Look right, Pause, Steering axis,
  Steer left / right (analog and digital), the performance overlay);
- **Player N menu buttons**: a reset row, then the DualShock 2's buttons and
  sticks, as the game's menus read them.

Each row has a live meter (the button's pressure, or the stick's position) and
two columns: the **controller's** inputs and the **keyboard's**. Select a row,
then:

- **Cross** (or a tap): release everything, then press the new input. A key
  replaces that action's keyboard input; any other input (a pad button,
  trigger or stick, a back paddle, a wheel axis or button) replaces its
  controller input. The other column keeps its input. Esc, Android Back or a
  tap / click cancels instead (so those keys can't be captured: choose the
  layout again to get them back), and mouse buttons aren't captured (set them
  in `config.ini`, e.g. `mouse.left`). A button or key on Steer, Look left /
  right, Look ahead / behind or a stick axis is refused: it could push it only
  one way (bind it to Steer left / Steer right, Look left / Look right or Look
  back, or the D-pad). A stick captured on Steer or a stick axis gets
  `deadzone=0.08`; a wheel's axis gets none, and the wheel's saved sets drop the
  `deadzone=0.08` earlier versions gave it (issue 134). In races Steer's dead zone
  is the **Steering dead zone** setting (see Race controls). An axis that rests at an
  end (a pedal, a joystick's trigger) captured on a button or a stick half reads
  over its whole travel (`pedal`, with `invert` when it rests at +1), not from
  half way; one resting in the middle (combined pedals) keeps its half.
- **Steering axis** takes a stick or wheel. **Steer left/right (analog)** drives
  one side of the axis (A and D by default). **Steer left/right (digital)**
  uses the original directional buttons (D-pad and arrow keys). Both can
  stay bound. When assigning a steering key to another race control, choose
  **Remove** to free that key from steering or **Keep both** to share it.
- **Square**: add an input instead of replacing
- **Select** (Delete on the keyboard): clear the highlighted column
- **Left/Right**: switch between the two columns

While an input is being captured (up to 6 s) Settings takes nothing else, and
the captured press does not also act on the page.

A player's bindings are two sets. The **controller's** is one per kind of
controller (gamepad, wheel), saved to `[playerN.bindings]` / `[playerN.race]`
for a gamepad and `[playerN.wheel.bindings]` / `[playerN.wheel.race]` for a
wheel. The **keyboard's** is one per player whatever the controller (Keyboard
only included), saved to `[playerN.keyboard.bindings]` /
`[playerN.keyboard.race]`. Custom profiles from before the two sets are split
once by input type (above). The keyboard's set also holds `tilt`, so tilt
steering works whatever the controller, a phone with no pad included.

**Race controls** offers **Modern**, **GT3 original** and, once custom race
controls exist, **Custom**; the **Menu buttons** row offers the device kind's
layout and **Custom**. Choosing a layout keeps the custom set: it stays saved
(`[playerN] race_custom = off` / `menu_custom = off`) and choosing Custom brings
it back. Editing a row while a layout is chosen makes custom bindings from that
layout as it stands (both sets) plus the edit; if another custom set is kept,
Settings asks first ("Replace your custom race controls with GT3 original plus
this change?", Cancel focused).

Under **GT3 original** the race reads the menu pad, so the race list shows each
action's menu button ("Accelerate (Cross)") and the menu buttons' inputs. R3
(the right stick's click) looks back there as well as L1, as Look back is the
right stick's click in Modern: the list shows "Look back (L1, R3)" with both
buttons' inputs, and the performance overlay none. Editing one there starts
custom race controls from GT3 original's mapping plus the change, with R3's
inputs on Look back.

**Inputs from other devices.** Any binding can come from any connected
controller, for either player: a brake pedal set, a second pad's trigger, a
shifter. Capture takes every connected pad, wheel and joystick. An input from
the player's own Controller is saved as usual. One from another device names
that device and shows its name ("DualSense Wireless Controller 2: Left trigger",
"G29 Pedals: Axis 2"; numbered among connected devices of that name). The
binding's `device=` option holds the name, then what tells devices of that name
apart: the device's serial number when the system reports one (Sony pads give
their Bluetooth address), otherwise its USB port path, otherwise its order among
them (`#2`). The name must match first; a binding whose serial or port path
isn't connected does nothing (it never falls back to a look-alike), and a tag
never reads the player's own Controller. Auto never gives a named device to the
other player. The layouts' own buttons stay on the Controller. Races use GT3's
steering-wheel path when Steer (LX) is bound to a wheel, and wheel forces go to
that wheel; rumble stays on the Controller.

The back paddles are controls of their own: capture takes them like any
button and they show as **Right paddle**, **Left paddle** (and **Right paddle
2**, **Left paddle 2** for a second pair). A paddle does one thing: binding it to
an action (Reverse, say) takes it off the one it had (shift); clearing Shift up
or down, or rebinding it to another button, takes shift off the paddle.

The **Settings** screen (Controls, Rumble & FFB and Touch pages) edits the
`[playerN]` controller/keyboard/race/rumble/rumble_strength/steering curve keys and bindings (and `[player1]
phone_vibration` on Android), every `[ffb]` key and every `[touch]` key
described below, and applies them immediately.

In the game's own menus, Options → **Key Configuration** shows a **Controller
Settings** button in place of the DualShock 2 table: Cross or Circle (or a tap)
opens Settings on the Controls page over the game, with player 1's Controller
row selected and the bindings below it. Its back button then reads **Back to
game**; it, or Triangle / Esc, returns to the Key Configuration page as it was
from anywhere on the page (buttons still held at that moment are ignored until
released). Triangle / Esc on **Customize layout...** (Touch) also goes straight
back to the game; the layout editor's **Done** returns to Settings.

## Config syntax

```ini
[player1]
controller = auto      ; auto, part of a device name ("DualSense", "G29"), or keyboard (only)
keyboard = on
race = modern          ; race layout (modern | gt3), used when there is no [player1.race]
rumble = auto          ; race rumble: auto (modern) | modern | gt3 (see Native features)
rumble_strength = 1.00 ; race rumble strength, 0..2 (0: off; triggers and wheels stay on)
steering_curve = 1.00  ; race steering = |x|^curve, 0.5..2.5 (see Race controls)
wheel_steering_curve = 1.00 ; the same for a wheel
steering_deadzone = 0.08 ; race steering's dead zone, 0..0.3 (see Race controls)
wheel_steering_deadzone = 0.00 ; the same for a wheel
clutch_grip = 1.00     ; how far the Clutch is pulled in where the clutch starts to grip, 0.05..1 (see Clutch pedal)
clutch_engaged = 0.00  ; how far it is pulled in where the clutch is fully engaged, 0..0.95, below clutch_grip
phone_vibration = off  ; Android, player 1 only: rumble on the device's own motor (see Native features)
mouse_steering = off   ; computers: off | steer | pedals (see Mouse steering)
mouse_steering_width = 0.50 ; the part of the window's width from full lock left to full lock right, 0.1..1

[player1.bindings]     ; the menu pad, a gamepad's inputs ([player1.wheel.bindings], [player1.joystick.bindings])
Cross  = pad.south
LX     = pad.leftx deadzone=0.08

[player1.keyboard.bindings]  ; the menu pad, the keyboard's and tilt (whatever the controller)
Cross  = key.Return
LX     = tilt curve=1.5

[player1.race]         ; the race pad: targets are GT3's buttons (Cross = accelerate ...)
Cross  = pad.righttrigger curve=1.4
Square = pad.lefttrigger
LX     = pad.leftx deadzone=0.08

[player1.keyboard.race]
Cross  = key.W ramp=0.12
Square = key.S ramp=0.08
LX-    = key.A ramp=0.2
LX+    = key.D ramp=0.2
```

Each section replaces its set's layout when present and keeps only that set's
inputs: keys, mouse buttons and `tilt` in the `.keyboard` sections, everything
else in the others.

**Targets:** `Select L3 R3 Start Up Right Down Left L2 R2 L1 R1 Triangle
Circle Cross Square`, and the axes `LX LY RX RY`, optionally as halves
(`LX-`, `LX+`).

**Sources** (alternatives separated by `|`):

| Source | Meaning |
|---|---|
| `key.<name>` | Keyboard scancode by SDL name; spaces become `_` (`key.Left_Shift`) |
| `pad.<button>` | `south east west north` (or `cross circle square triangle`), `dpup dpdown dpleft dpright`, `leftshoulder rightshoulder`, `leftstick rightstick`, `start back guide`, `paddle1..4`, `misc1`, `touchpad` |
| `pad.<axis>[+/-]` | `leftx lefty rightx righty lefttrigger righttrigger`; `+`/`-` selects a half |
| `joy.axis<N>[+/-]` | Raw joystick axis (wheels and pedals) |
| `joy.button<N>` | Raw joystick button |
| `joy.hat<N>.<up/down/left/right>` | Joystick hat direction |
| `tilt[+/-]` | Controller roll from the accelerometer (±45° = full lock; turning clockwise = positive). On phones and tablets the reading is remapped to the current screen orientation; sensor jitter is smoothed (a 1€ filter) |
| `mouse.<left/right/middle>` | Mouse button |
| `mouse.x[+/-]`, `mouse.y[+/-]` | The cursor's place across the game's window (computers): −1 at the left / top edge, 0 in the middle, 1 at the right / bottom edge. `saturation=` sets how far from the middle counts as full |

**Options** (after a source):

| Option | Effect |
|---|---|
| `deadzone=0.1` | Inner deadzone, as a fraction of the range (Steer in races: the Steering dead zone setting instead) |
| `saturation=0.9` | Input level that already counts as full |
| `curve=1.5` | Response exponent; >1 gives finer control near rest |
| `scale=0.8` | Output multiplier |
| `invert` | Flip the axis |
| `pedal` | Map a −1..1 axis to 0..1 (combine with `invert` for pedals resting at +1) |
| `ramp=0.2` | Seconds to reach full value (makes digital inputs analog) |
| `threshold=0.3` | Pressure at which an analog source counts as a digital press (default 0.12; a `pedal` on the race pad 0.02, so it presses from the start of its travel) |
| `device=G29%20Pedals` | Read it from that device instead of the player's Controller (below; `%20` = space, `@s:` serial, `@p:` port path) |

When several bindings target the same button, the strongest value wins.
Axis contributions are summed and clamped. A binding whose source isn't there
(device not connected, no such axis or button, a key while the keyboard
doesn't drive the player) does nothing, whatever its options.

## Mouse steering

On a computer the mouse can steer races like a wheel (**Settings → Controls →
Mouse steering**, `[playerN] mouse_steering`): the cursor's place across the
game's window is the steering, its middle straight ahead. **Steer** (`steer`)
steers only; **Steer + pedals** (`pedals`) also accelerates with the left
button and brakes with the right one (ramped, like the keyboard's keys). It
adds to the race controls in use, whatever the layout or controller: the
stronger of the mouse and the other inputs wins. The menus never read it.
**Mouse steering width** (`mouse_steering_width`, 0.1..1, default 0.5) is how
much of the window's width the mouse crosses from full lock left to full lock
right. The Steering curve applies to it, the Steering dead zone does not. While
driving with it on, the cursor stays in view and can't leave the game's window
(pausing lets it go). It reads the mouse only while the game's window has the
focus.

## Race controls

The race pad's buttons keep GT3's meaning, and the race layout (per player:
`[playerN] race`, or **Race controls** in Settings) chooses what drives them:

| Action (race pad button) | `modern` (default) | `gt3` (the original's DS2 layout) | Modern keyboard, player 1 | Modern keyboard, player 2 |
|---|---|---|---|---|
| Steer (LX, D-pad) | Left stick / D-pad | Left stick / D-pad | A/D (ramped), ←/→ | J/L (ramped) |
| Accelerate (Cross, pressure) | Right trigger | Cross | W / ↑ (ramped) | I (ramped) |
| Brake (Square, pressure) | Left trigger | Square | S / ↓ (ramped) | K (ramped) |
| Handbrake (Circle) | Circle / B | Circle | Space | M |
| Shift up / down (R2 / L2) | Cross / Square (A / X), back paddles | R2 / L2 | E / Q | O / U |
| Reverse (Triangle, pressure) | L1 (held) | Triangle | R | H |
| Change view (R1) | Triangle / Y | R1 | C | period |
| Look back, held (L1) | R3 | L1, R3 | X | comma |
| Look around (RX / RY, ours) | Right stick | Right stick | Home / End (left / right), Page Down (behind) | unbound |
| Pause (Start) | Start | Start | Esc, P | ; |
| Performance overlay (R3, ours; developer tool) | unbound | unbound | unbound | unbound |

Players without these keys rebind them in Settings → Controls.

There is no respawn, as in GT3: a car stays where it is. The performance overlay
is off controllers by default (under `gt3` the menu pad's R3 looks back in a
race); bind it under the race controls in **Settings → Controls** if wanted. In time
trials, free runs, machine tests and licence tests the controller's own Select (the
menu pad's: Back / Select, Tab on the keyboard) shows or hides the ghost, as in the
original; so does the [touch controls](#touch-controls-phones-and-tablets)' ghost button (ours).

**Look around** (ours): the stick's direction is where the view
turns (right: 90° right, pulled back: behind, pushed up: ahead), eased there
and back ahead when the stick is let go. In-car the view turns where the eye
is; the chase views go round the car. Look back takes over while held, the
mirror is hidden while the view is turned to the side, and it is off in the
disc's demonstrations, replays and VR (the headset looks around). In Settings
the stick is on **Look left / right** and **Look ahead / behind** (`RX` and
`RY` on the race pad); buttons and keys go on **Look left** and **Look right**
(`RX-` / `RX+`), and behind is Look back's. Replacing the stick on Look left /
right keeps them.

Change view cycles in-car (with mirror), in-car without mirror, chase and far
chase; `[race] views = gt3` (Settings: Race views) keeps GT3's own two, in-car
and chase. Your own cameras (Settings > Cameras) that are enabled come next,
in their list's order, before the cycle starts again. Your first race starts
in-car with the mirror. The game remembers each player's last driving view
across races and app restarts. Changing the camera in a replay leaves that
choice alone.

The camera editor (Settings > Cameras > a camera's Edit view, or New camera):
the left mouse button or one finger rotates the camera (round the car or in
place, as the panel says), the right button the other way, the middle button,
Shift + left button or two fingers move it, the wheel or a pinch moves it nearer
or farther, Ctrl + wheel zooms (field of view). On a controller the left stick
moves it, the right stick rotates it, L2 / R2 move it down / up, the D-pad
works the panel (up from its first row, the Camera / Mirror pages and Hide,
Cancel and Save; Cross presses them), L1 / R1 switch between the Camera and
Mirror pages, Select hides the panel, Start saves and Triangle leaves. The
legend at the bottom shows the controls of whatever was used last: the
controller, the keyboard and mouse, or touch. On the Mirror page a drag or the
left stick moves the rear-view mirror, the wheel, a pinch or L2 / R2 size it.

The panel's first row is the Anchor, what the camera hangs off: **Follows the
car** (trails its turns, level, like the chase view), **Fixed to the car**
(pitches and rolls with it), **Hood** (a seat on the hood that comes from the
car body's own shape, so it lands on the bodywork of any car), **Roof** (a seat
just over the roof behind the windshield, found the same way) or **Driver's
seat** (at the driver's eye). On the Hood, the Roof and the Driver's seat, the Fore/aft,
Sideways and Height sliders nudge the seat (Sideways at 0 is dead center) and
drags on the picture only aim the view. **Body roll** is how much the view
rolls with the car's body roll in corners, 0% keeping the horizon level; while
it is selected the frozen car rocks so its effect shows (following the car is
always level). **Tilt** is a fixed tilt of the view. **Your car: Shown** draws
the car but fades it out while a camera on or in the car looks back across it,
and back in after (not on the Roof, which looks back over the roof); Hidden gives GT3's floating in-car look. **Reset** puts the
camera back where its anchor starts (the chase view, over the roof, the hood's
center seat, the roof's seat, the driver's eye); Reset rotation turns it straight along the car
and takes out its tilt, keeping how far it looks up or down; Undo changes goes
back to how it was when the editor opened.

With `gt3` the race reads the menu pad itself, so every button does what it
did on a DualShock 2. Reverse is its own held input in both, as in GT3:
shifting down never selects it. Wheels keep their pedals and buttons in both
layouts, and the back paddles shift in both (under `gt3` they press R2 / L2).
Configs from before per-player layouts used
`[race] buttons = gt3 | ours | auto`; it is read once as the default
(`ours` → `modern`; `auto` → `gt3` with the old `classic` preset). The touch
controls press the race pad's buttons directly.

In every race the race pad goes through GT3's own pad read, as a DualShock 2 with pressure buttons (the D-pad's
pressure steers with GT3's digital turn-in, R2 / L2 shift; a wheel as
GT3's steering wheel). **Analog response** (Settings > Controls, `[race]
analog_response`): `linear` (default) makes every analog input, sticks, triggers
and pressure buttons, wheels, touch and tilt, steer, accelerate, brake and pull
the handbrake exactly as far as it is moved, after GT3's own shaping (from its
least step: 10 % of a pedal); `original` keeps GT3's DualShock 2 curves as they
are (no steering over the stick's inner 29 %, full lock from 88 %; full throttle
from 18 % of the pressure range, brake 33 %, handbrake 10 %). With `linear` the
steering keeps the device's own resolution, not the DualShock 2 stick's 256 steps
(a 900° wheel moved in 3.5° steps, a dead zone around its centre; issue 134);
with `original` a wheel reads as the GT Force's 10 bits. The physics is the
same either way, and replays keep what the race got. The automatic or manual
gearbox is the race entry's pedal style (the gearbox setting, as in GT3).

**Steering curve** (Settings > Controls, per player: `[playerN] steering_curve`,
and `wheel_steering_curve` while a wheel steers) shapes the race's steering
before GT3's pad read: the car steers ((x + 0.1)^curve − 0.1^curve) /
(1.1^curve − 0.1^curve) of the way to full lock for x of the input's travel
(0.1..2.5, 1 = as far as it is moved): |x|^curve eased at the centre, at most
~3.7 times linear there (a plain power below 1 starts infinitely steep, and a
wheel's force feedback oscillated around the centre). Above 1 is finer near the
centre (a wheel set to a small rotation); below 1 is quicker off it (a large
rotation). Full lock stays at the end of the travel. The menus read the input as
it is.

**Steering dead zone** (Settings > Controls, per player: `[playerN]
steering_deadzone`, and `wheel_steering_deadzone` while a wheel steers) is how far
a stick or wheel axis on Steer moves off the centre before the race steers, as a
fraction of its range (0..0.3; 0.08 for sticks, 0 for wheels: 36° of a 900° wheel's
turn at 0.08, issue 134). In races it takes the place of those bindings' `deadzone`;
the menus keep theirs.

Replays, the pause window and the quick menus read the menu pad, as in GT3.
Start opens the pause, in replays too. In a replay, Cross switches between the
replay cameras and the view you drove with, and Up/Down change the followed car
(TARGET MANUAL); in the Video view mode (REPLAY OPTIONS) Cross, Circle, L1 and R1
cut to a new shot instead (presentation §G3). On a quick menu's main page,
Triangle or Square leave at once as its EXIT, except in championships
(presentation §C2).

In replays (post-race replays, quick menu REPLAY and Replay Theater; not attract demos,
menu backdrops, demonstrations or the Analyzer), these buttons, which the replay pad above
leaves free, pause, step and change the speed:

- **Square**: pause or play. A thin timeline low on the screen shows while the replay is
  paused (the time, the total and the speed when it is not 1x). The buttons' prompts show
  above it from the first step, jump or speed change, and fade 3 s after the last.
- **L2 / R2**: while paused, one frame back / on (hold to repeat); while playing, 10 s back / 5 s on.
- **L1 / R1**: while paused, 10 s back / 5 s on (the longer jump back leaves room to step or play on to the
  moment wanted).
- **Triangle**: the next speed (1x, 2x, 4x, 1/4x, 1/2x). The car sounds stay off at any speed
  but 1x.
- **R3** while paused: Photo mode on that frame.
- The replay pause's Select list has **Step through replay**: the replay paused with its timeline.
- A mouse, a finger or the VR pointer on the timeline: click or drag along it to move there
  (the replay holds while it is dragged), the wheel steps a frame (a second while playing). On a
  touch screen a tap on the timeline opens buttons above it (-10 s, -1 frame, Play / Pause, +1 frame,
  +5 s and the speed), which close 4 s after the last tap.

### Clutch pedal

Ours: GT3 works the clutch for the driver (physics §2.4). Bind **Clutch** (Settings →
Controls, the race controls' **clutch and H-pattern shifter** rows; `Clutch` in
`[playerN.race]`) to a wheel's clutch pedal, a trigger or a button, and in MT you work
it yourself; nothing is bound by default, and in AT it does nothing.

- Pressed home, the clutch is open: the engine revs freely and the gears change
  without the shift's throttle cut and blip.
- Off home it slips, passing up to 1.5 times the engine's full-throttle torque as the
  pedal comes up, and locks once the engine and wheels turn together. A locked clutch
  slips again when the engine's torque is more than the pedal lets it carry.
- So you pull away yourself: hold the revs and let the pedal out. GT3's launch at a
  set rpm is gone.
- It takes up gradually: as the engine nears the speed the clutch is pulling it to, the
  clutch eases off (over about 0.15 s of the engine's own inertia), so the lock comes
  without a jolt.
- The engine never stalls: letting the pedal out with too few revs, the clutch passes
  no more than keeps the engine at idle, and the car pulls away on the engine's own
  torque. Below idle a locked clutch slips; it locks again about 50 rpm above idle.
- Shifting without it still works, as GT3's clutchless shift.
- The handbrake no longer opens the clutch for you, as GT3's does on cars whose driven
  axle is the rear: pull it alone and the engine keeps driving against it; press the clutch
  with it for GT3's handbrake turn.

**Clutch starts to grip at** and **Clutch fully engaged at** (Settings → Controls,
under the **Clutch** row once one is bound; `clutch_grip` and `clutch_engaged` in `[playerN]`) set
where on the pedal's or trigger's travel the clutch takes up, each as how far it is
pulled in (0% released, 100% all the way). Pulled in further than the grip point the
clutch is fully disconnected; let out past the engaged point it is fully connected and
the trigger changes nothing more; between the two it slips. Setting one past the other
pushes the other along (they stay at least 5% apart). The defaults (100%, 0%) use the
whole travel. A trigger usually feels better with margins at both ends, for example
grip at 75% and engaged at 25%. The race records the clutch after these, so a replay
plays back the same whatever they are later.

The race records the pedal with each frame (race record version 9, which older versions
don't read). Online, the others' games see the car
through its states; its frames reach them without the pedal.

### H-pattern shifter

Ours: GT3's gearbox only shifts one gear up or down (R2 / L2) and has no neutral, so
a wheel's gated shifter gets race controls of its own: **Gear 1** to **Gear 7** and
**Gear R** (Settings → Controls, the race controls' **H-pattern shifter** rows;
`Gear1` .. `Gear7`, `GearR` in `[playerN.race]`). Nothing is bound by default, and
any button or key can stand in for a gate. They work in MT; in AT they do nothing.

- A gear's gate: the race presses R2 or L2 for the player, every other frame (GT3's
  shift lock-out takes a release between two shifts), until the car is in that
  gear: 2nd to 5th is three up-shifts in 0.1 s. A gate above the car's top gear is
  its top gear. While a gate drives the gearbox, the player's own shift buttons
  are ignored.
- **Gear R**: while it is held, the throttle drives the reverse input (Triangle),
  GT3's reverse in MT, so the throttle backs the car up.
- Neutral (no gate): the car keeps its gear, and R2 / L2 shift as ever. A gear
  chosen with a gate is still reached after the gate is let go, so a button tapped
  once selects its gear; reverse lasts only while its gate is held.

The race reads (and records) the shifts as pad presses, as a DualShock 2 would
make them, so replays play them back (`src/race/h_shifter.h`).

### Song controls

Ours, with the [player's own music](MUSIC.md) or the disc's: in a
race whose music is playing (not licence tests, the attract demo, jingles or the
quick menus' music, and not with Race BGM off), **Next song** and **Previous
song** skip through the race songs. Previous goes back through the songs played
(the first one starts over), then Next and the songs' ends go forward through them
again before new ones come from the playlist. They work three ways:

- **Chords** (Settings → Controls → Player N song controls; none by default):
  one to four inputs held together, the last one pressed fires it. A chord is
  keys, or one controller's buttons, triggers and stick directions. Once it fires,
  its inputs do nothing else until each is let go: R1 + D-pad Left skips a song
  without steering. The inputs pressed before the last one still do their own
  thing until then, so start a chord with one that does nothing in a race (on
  the Modern layout, RB or Select). Cross on the row, then hold the inputs and let go;
  Square adds another chord, Select (Delete) clears the highlighted column.
  Saved per player:

  ```ini
  [player1.actions]
  next_song = pad.back+pad.rightshoulder | key.]
  previous_song = pad.back+pad.leftshoulder
  ```

- **The pause screen** shows the song (title and artist) under the pause window,
  with the menu pad's L1 / R1 to skip, labelled with the inputs they are on. The
  music stays paused, as in GT3: a song chosen there starts when the race goes on.
  Settings → Audio → **Show track on pause** (`[music] show_song = off`)
  hides it, and L1 / R1 then do nothing there.
- **Touch**: the driving layout's song buttons (`drive.music`, above), hidden until shown in
  Settings → Touch → Customize layout (to keep the driving layout to the race's controls).

A skip while driving shows the new song under the mirror for four seconds (also
hidden with Show track on pause off).

## Force feedback (`ffb`)

**Settings → Rumble & FFB** holds each player's **Rumble**, **Rumble strength**, **Phone
vibration** (Android, player 1) and **Test rumble**, then these effects for all
players under **Triggers and wheels**.

Beyond DS2 rumble, the race sends a per-frame driving state
(`InputManager::set_force_feedback`: speed, brake, the ABS level, steering
force, impacts, the edge of grip under throttle) and each player's device turns it into native feedback:

| Device | Effect |
|---|---|
| DualSense (PS5) | Adaptive triggers. The one bound to the brake (Square): resistance after 20 % of travel, lighter at low speed; an 18 Hz vibration while the ABS is working, by its level from zero. The one bound to the throttle (Cross): a 60 Hz buzz as the driven wheels near the edge of their grip, by the traction level in eighths, up to `throttle_buzz` at full (half by default; a higher buzz and a lighter one move the trigger, and so the throttle, less). The level the buzz follows rises in a tenth of a second and falls in a quarter, starts at an eighth, and stays on until the traction level has been zero for 0.3 s: at a tire's best the level flickers on and off tick to tick, and each start of the buzz would kick the trigger. Both sent in one packet with `SDL_SendGamepadEffect`, only when an effect changes (SDL's trigger rumble does nothing on a DualSense). The packet carries the motors' rumble as SDL's own packets do: without it the controller switches back to its audio haptics and the rumble stops until the next change. A DualSense plays the small motor (the right grip) much lighter than the large one, so its level is sent 1.75 times stronger (at most full; `dualsense_rumble`), and Modern's lean is milder there (see Rumble) |
| Xbox One/Series | Impulse triggers (`SDL_RumbleGamepadTriggers`), each level played as 0.3 + 0.7 × the level: the small motors hardly turn at the bottom of their range. The brake's throbs at 10 Hz while the ABS is working, between that and 40 % of it (not on and off: a short pulse ends before the motor has spun up); the throttle's holds the traction level. `trigger_force` scales the brake's and `throttle_buzz` the throttle's: the defaults play the levels as they are, 0 none |
| Wheels with force feedback | SDL haptics: GT3's own steering-wheel force as a constant force, sent at each of its 1/127 steps, over a spring, shaped by **Wheel force** (below). The wheel's own autocentre is switched off while driving. Such a wheel gets no DS2 rumble: SDL's joystick rumble on Windows (DirectInput) and macOS resets the wheel's force feedback when it starts, which removed these effects at the start of every race (issue 119) |

The ABS level (`VehicleTelemetry::abs_level`, 0..1, the strongest wheel's) is
GT3's own ABS at work (physics §4.5): past the tire's best braking slip it takes
the slip over that target times G g of the pressure off. A car without the ABS
(G 0) gives how far past that slip a wheel is locking, over 0.5. A brake
pressure below the pedal does not count: GT3 also limits it by the tire's peak
force, stopped or not.

The traction level (`VehicleTelemetry::traction_level`, 0..1) is the same idea
under throttle, on the wheels GT3's TCS reads. Two shares of what the tire has
(physics §3.8): along the wheel, its slip over the tire's best drive slip (the
TCS's target, 0.18 on tarmac); across it, how much of the friction circle the
slip-angle force takes, or past the tire's best slip angle that angle over it.
Combined as a circle of their own, 1 is the edge of grip: the level rises to
0.4 from 85 % of the edge, then by 0.6 × how far past it, full at twice. A TCS
that is cutting gives at least 0.4 + 0.6 × the share of the throttle it takes
off, since it holds the slip short of the tire's best. The level is scaled by
the pedal up to half travel, and none shows while the computer drives. On the
disc's recorded time trial laps it shows for about a sixth of the time on
throttle.

**Wheel force** (`[ffb] wheel_mode`, Settings → Rumble & FFB):

| | GT3 original | Modern (`auto`) |
|---|---|---|
| Steering force | GT3's: the front tyres' lateral force, the road under them and a little resistance to turning the wheel | GT3's, lighter in understeer |
| Spring | Plain, the same at every speed | Light when stopped, full from 120 km/h; lighter in understeer and gone in a slide |
| Impacts | Nothing | A kick of up to half the wheel's force |

GT3's lateral term reaches its limit by about 3 degrees of front slip, so past that its force stays flat as more lock goes on, and only the car's lean takes some off. **Understeer lightening** takes that share off at GT3's full understeer (the yaw rate short of what the steering asks), and the spring goes with it. GT3's understeer and oversteer indicators jump from tick to tick, so the wheel eases towards them over a quarter of a second (`ffb::eased_indicator`).

GT3 sends a wheel one constant force a frame and no spring, and never touches the Logitech wheel's own spring, which stays on while it plays. Its strength on a GT Force isn't known, and SDL's DirectInput open turns a wheel's own spring off, so GT3 original plays a plain spring on every wheel at **Centring spring**.

**Steering force** (`steering`) and **Centring spring** (`spring`) go to 0 apart, for the spring alone or the force alone; **Wheel strength** scales both.

The game's **GT FORCE** option switches a wheel's force for its player, as in GT3; **Vibration** doesn't, and switches the triggers.

**Android and the Quest** play no force feedback on wheels themselves. A Logitech G29 (in PS3
mode), G27, G25 or Driving Force GT on USB gets it from SDL's own Logitech driver, which talks to
the wheel directly: the first time, Android asks whether GT3 Revisited may use the wheel. Refused,
and on other wheels, the wheel steers without force feedback.

Effects stop by themselves ~0.25 s after the last update (pause, menus).
The brake and throttle triggers are found from the race bindings: whichever of
`pad.lefttrigger` / `pad.righttrigger` drives Square (brake) and Cross (accelerate).

```ini
[ffb]
enabled = on
triggers = on          ; DualSense / Xbox trigger effects
wheel = on             ; wheel spring and steering force
wheel_mode = auto      ; auto (modern) | modern | gt3
strength = 1.00        ; overall wheel force, 0..2
steering = 1.00        ; steering force, 0..1
spring = 0.60          ; centring spring, 0..1 (Modern: at speed)
understeer = 0.50      ; Modern: force taken off at full understeer, 0..1
trigger_force = 0.60   ; DualSense brake resistance, Xbox brake trigger's ABS throb, 0..1 (0: none)
throttle_buzz = 0.50   ; the throttle trigger's buzz at the edge of grip, DualSense and Xbox, 0..1 (0: none)
invert = off           ; flip the wheel's steering force if it pulls the wrong way
```

Implementation: `src/input/force_feedback.*` (effect shaping is unit-tested in
`tests/test_platform_ffb.cpp`; on a DualSense, SDL accepts every effect we send; Xbox impulse triggers and wheel
forces are not yet tested on hardware, see docs/dev/PLATFORMS.md).

## Touch controls (phones and tablets)

Without a controller, an on-screen overlay drives player 1's virtual
DualShock 2. It is merged into the pad like any other device, so everything
above (pressure, menus, rumble targets) behaves the same.

The overlay appears on the first touch (on Android and iOS it is shown at
start unless a gamepad is connected) and hides as soon as a gamepad or the
keyboard is used. The Android back and volume keys do not hide it.

While a replay or demonstration plays, the controls fade out 3 seconds after the
last touch. A tap anywhere brings them back; it only shows them and presses
nothing. They stay up while a finger is on them, and are always shown in the
replay's pause menu.

Each screen picks a layout:

| Layout | Controls |
|---|---|
| Menu (default) | D-pad (slide between directions), Cross / Circle / Square / Triangle, L1, R1, Select, Start. Taps away from the controls go to the screen underneath |
| Driving (race screen, while racing; its pause and quick menus use Menu) | Left and Right buttons in the bottom corner (a thumb can rock from one to the other; `steering = buttons`, the default): they press the race pad's D-pad, so the car steers as GT3 steers with a DualShock 2's D-pad (full lock, turned in at its slow digital rate and let back faster). With `steering = drag`, a steering zone on the left half instead: put a finger down anywhere and drag sideways (the touch-down point is centre). Gas (Cross) and brake (Square) pedals on the right: the higher the finger on the pedal, the more pressure; a finger can slide from brake to gas. Shift up / down above the pedals, reverse above shift up, handbrake (Circle) left of the brake, and pause (Start), camera and look back (REAR: L1, held) at the top; they press the race pad's buttons, so they work with any [race layout](#race-controls). Reverse is GT3's own reverse (Triangle): hold it to back up (it takes over from the gas while held, as in GT3), then press the gas to drive forward again. It sits out of the way of the thumb on the pedals (on 20:9 phones in the side bar, clear of the lap times), and only a finger put down on it reverses: a thumb sliding onto it never does, and one on it can slide on to the pedals. Where the screen is too short for it above shift up (the largest control sizes), it sits above the handbrake. Left of pause, Previous / Next song (the [song controls](#song-controls)): hidden until shown in the layout editor. A finger put down on the open screen, at least 20 units from every control (with tilt steering the steering zone is open screen), looks around (`look = drag`; Settings → Touch → Look around): drag sideways to turn the view, 96 units (15 % of the 640-unit width) for 90°, twice that for behind; lift it and the view turns back ahead |
| Photo (a paused replay's photo mode; ours) | A left stick in the bottom-left corner (the pad's left stick: drag the knob, out to its rim for full speed) moves the camera; UP / DOWN on the right (R2 / L2) raise and lower it, ROLL L / ROLL R beside them roll it while held; BACK (Circle), MENU (the camera menu: follow setting, shutter, aperture, aspect, orientation and grid, each row between < and >) and SAVE (Cross) along the top. No D-pad. The crosshair in the centre is a button: held for half a second it focuses where it points (it flashes red when focused). One finger elsewhere on the open screen aims the view, the picture following the finger; two fingers pinch to zoom. Like a replay's, the controls fade off the picture 3 s after the last touch, all but SAVE, which stays (a tap on it saves without bringing the others back) |

```ini
[touch]
mode = auto            ; auto | on | off
steering = buttons     ; buttons (Left / Right) | drag | tilt (roll the device like a wheel)
pedals = position      ; position | area (touch pressure/size, where the screen reports it) | full
pedal_min = 0.35       ; pressure at the bottom of a pedal (position mode)
steer_range = 0.14     ; drag distance for full lock, fraction of the 640-unit UI width
look = drag            ; drag (a finger on the open screen looks around) | off
tilt_range = 45        ; tilt steering: degrees of roll for full lock
tilt_deadzone = 0.04   ; fraction of full lock
opacity = 0.50
size = 1.00            ; 0.6 .. 1.6
left_handed = off      ; mirror the layout (pedals on the left)
drive.gas = left 60 bottom 120 size 1.2   ; the layout editor's changes (below)
drive.camera = hidden
```

### Customizing the layout

Settings → Touch → **Customize layout...** shows the controls on the whole
screen as they sit in a race (Driving) or the game's menus (Menus). Tap a
control to select it, drag it anywhere, resize it with a pinch, the mouse
wheel or − / + (50–200 %, on top of `size`), and hide it or bring it back.
Reset puts one control back; Reset layout the whole page. Every change is
saved at once; Done or the back key leaves. The toolbar hides while a control
is dragged, then takes the free spot nearest the middle (when there is none,
it covers as little as it can and never most of a control); drag its
background to put it somewhere else. The four face buttons move and
resize together, and so do the two steering buttons (left-handed, they keep
Left on the left). Hidden controls are not drawn and take no touches; a
control placed over the steering zone takes its touches first.

Each changed control is one `[touch]` key, `drive.<control>` or
`menu.<control>`:

| Layout | Controls |
|---|---|
| `drive.` | `gas`, `brake`, `up`, `down`, `handbrake`, `reverse`, `pause`, `camera`, `steer` (the steering buttons), `music` (Previous / Next song), `extra` (an app's extra button, below), `ghost`, `line` (the ghost and racing line buttons, below) |
| `menu.` | `dpad`, `buttons` (Cross, Circle, Square, Triangle), `l1`, `r1`, `select`, `start` |

An app built on the engine may add one button of its own to the driving layout, above shift down
(`TouchControls::set_extra_button`): held, it holds one of the app's extra controls
(`input/extra_controls.h`) on player 1's pads, as a binding of that control does. GT3 has none.

Two more buttons of the driving layout show or hide the ghost and the racing line, each there only
while the run has one (`Screen::touch_switches`, `TouchControls::set_switches`). They sit at the
screen's edge over the steering, the line's above the ghost's; one alone takes the upper place. Each
is gray while what it switches is hidden. A finger sliding onto one presses nothing. GT3 has the
ghost's, in time trials, free runs, machine tests and license tests once there is a ghost;
its license tests' course line has no switch. An app reads them with
`TouchControls::action_pressed` (`TouchAction::Ghost`, `TouchAction::Line`).

The value is `[left|center|right <x> top|bottom <y>] [size <s>] [hidden|shown]`
(`shown`: the song buttons, which are hidden by default, shown):
the control's centre `x` units in from the left or right edge (or from the
screen's centre line, + = right) and `y` in from the top or bottom edge of
the area the controls keep to (the screen less a 14-unit margin, the cutout
and the rounded corners; the game area is 640×360 units, 480×360 or the
screen's shape with Settings → Display → Aspect ratio). Measured from the
nearest edge, a layout carries over to screens of other shapes. A moved
control may go past that area, right up to the screen's edges (beside a
punch-hole camera or into a rounded corner, issue 468); one that would go off
the screen is moved back onto it. Positions are for the right-handed
layout: `left_handed` mirrors a custom layout too. Controls without a key
stay where the layout puts them.

Controls anchor to the edges of the whole screen, not the letterboxed
16:9 game area, so on wide (20:9) phones they move into the side bars and on
16:10 tablets into the top and bottom bars. The default layout keeps clear of the display
cutout (`SDL_GetWindowSafeArea`) and, on phones, of the rounded screen
corners (`TouchControls::set_insets`, fed by `App::safe_area_window()`).
`opacity`, `size`, `left_handed` and the custom layout are previewed live on
the Settings → Touch page.

The Revisited launcher, lists, settings, editors and pickers use the landscape menu layout.
Tap a row or button directly, drag a list vertically, or drag a slider sideways. A tap on a
moving list stops it. A canceled contact, focus loss or a change of screen cannot complete a tap.
The Android back key goes back. These pages use `TouchLayout::None`. The last deliberate
input selects the layout and prompts once active contacts are up. A mouse wheel scrolls the
pane under the pointer. See `src/app/landscape.*` and `tests/test_landscape.cpp`.

`App::touch().safe_area()`
returns the part of the game area (`TouchControls::set_game_area`) that
the visible controls leave free (the whole area when they are hidden), so HUDs can inset themselves,
`App::touch().control_bounds()` lists the visible controls' drawn bounds (the
race HUD keeps its corner blocks in place unless one would cover them), and
`App::touch().clear_above()` moves a screen's own button up clear of them (the
title menu's "GT3R menu" button goes above the D-pad).

In GT3's own menus a tap on an item moves the cursor there and a second tap chooses it; a
mouse (or a VR controller's pointer) focuses the item it hovers over, so one click chooses
(a scrolling row such as the tune shop's parts holds still meanwhile; vertical scrolling
lists, which centre the cursor's item, still take a tap to move and one to choose). In the arcade course, class and
car pickers, tap an icon of the strip to move there and tap it again to choose; taps elsewhere
on the left / right third step through the entries. The Revisited lobby uses the same direct
controls as the launcher. Select a car or course to inspect it, then use **Choose** to confirm
(docs/dev/ONLINE.md "Pickers").

On desktop the mouse cursor hides over the game's window after 2 seconds without mouse use
(`App::idle_cursor`) and comes back with the next move, click or wheel turn; a touch doesn't
bring it back.

Screens choose their layout by overriding `Screen::touch_layout()`
(`TouchLayout::Menu`, `Driving` or `None`), and have them fade out while
untouched by overriding `Screen::touch_fades()` (the race screen's replays and
demonstrations; `TouchControls::set_fade`). On desktop, `GT3R_PHONE=1`
opens a window shaped like a 20:9 phone (cutout, rounded corners, phone UI
sizing, whole-window `--shot`s) and `GT3R_TOUCH_SHOW=1` shows the controls
without a touch, for screenshots. The logic is in
`src/input/touch_controls.*` (unit-tested in `tests/test_platform_touch.cpp`),
drawing and SDL event routing in `src/app/screen_touch_overlay.*`, the layout
editor in `src/app/screen_touch_editor.cpp`.

## Windows: Xbox controllers without XInput

Windows reads Xbox controllers through its Xbox driver (`xinputhid`, for Bluetooth pads).

**What happened.** The case seen: an Xbox Series X controller over Bluetooth LE on Windows
11 (045e:0b13, firmware 5.17).
- `xinputhid` was installed and attached to the controller's Bluetooth device.
- When the controller connected, `xinputhid` created its XInput device (`HID\…&IG_00`),
  configured it, then removed it and restarted the controller (setupapi.dev.log; Kernel-PnP
  event 430, "requires further installation").
- The controller came back as a plain `HID-compliant game controller` (`input.inf`) and
  stayed that way until it reconnected.

**Fix on the PC:** turn the controller off and on (or re-pair it). XInput then sees it
(`XInput#0`), and SDL treats it as a normal Xbox gamepad.

**Symptoms in that state:**
- the controller works as a generic HID game controller (`joy.cpl` shows it);
- XInput reports "not connected" (1167);
- SDL skips Xbox-branded devices on its other paths because it expects XInput to handle
  them, so the game sees no controller at all.

The game does not work around this state (a DirectInput fallback was tried and removed:
the triggers never reach DirectInput, and SDL's HIDAPI Xbox driver refuses `\\?\HID#` paths
on Windows). Reconnecting the controller is the fix.

If reconnecting does not help, re-pair it or update its firmware in Microsoft's Xbox
Accessories app.

Diagnostics:
- `gt3tool input <iso> [seconds]` lists what SDL sees, with presses and raw axes.
- Any XInput test tool (for example a short PowerShell script calling `XInputGetState`)
  shows whether XInput itself sees the controller.

