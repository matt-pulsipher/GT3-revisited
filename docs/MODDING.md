# Modding

## Publish your mod

Publish a **Mod** on GameBanana for GT3 Revisited and players can find it
in **Browse Mods**. Players who install it there can use **Check for updates**
to get new versions from the same submission. The browser excludes rated content.

### 1. Zip your mod folder

**Test your mod locally.** Place your mod folder inside `mods/`, enable it
in-game, and verify that everything works. If your mod is already working,
you're ready to package it.

Zip your mod folder, then open the ZIP to check that it contains one
top-level folder with `mod.ini` directly inside.
Include any assets and readme in that folder. Give each variant its own ZIP.

| Example ZIP | Paths inside the ZIP |
| --- | --- |
| Car | `club_edition/mod.ini`<br>`club_edition/cars/club_edition.ini` |
| Course | `club_ring/mod.ini`<br>`club_ring/courses/club_ring.ini` |
| Shader | `my_effect/mod.ini`<br>`my_effect/shaders/effect.glsl` |

See [ZIP limits and installer details](#publishing-a-compatible-zip) before uploading.

### 2. Choose a category

[Submit a mod for GT3 Revisited](https://gamebanana.com/mods/add?gameid=26834) on GameBanana.
Choose the category that best describes what players get.

| Your mod | GameBanana category |
| --- | --- |
| Cars | **Cars** |
| Courses | **Courses** |
| Shaders | **Shaders** |
| Anything else | **Other/Misc** |

### 3. Publish and update

Add screenshots, credits, a version, tested discs and any requirements.
Describe each download so players can pick the right variant. Wait for
GameBanana to finish analyzing and scanning the ZIP before trying the in-game
download. Test each game separately if you publish for multiple titles.

For updates, add the new ZIP and release notes to the **same submission**.
Keep the ZIP filename and the folder inside it stable across releases.

[Adding cars](#adding-cars) · [Adding courses](#adding-courses) · [Shader mods](#shader-mods) · [Mod layout](#layout)

## How mods work

Every asset the engine loads goes through a layered virtual filesystem
(`src/vfs/vfs.*`): **enabled mods, highest priority first, then the disc's
GT3.VOL**. A mod can therefore replace any file, or add new ones, without
touching the disc image.

## Installing mods

On the **Mods** screen:

- **Install ZIP** (Start) picks a .zip with the system's file picker and
  installs every mod in it. On a computer you can also drop the .zip onto the
  window while the Mods screen is open.
- **Open folder** (Select) shows the mods folder in the file manager. On
  Android the folder is in the app's private storage, so it opens in the
  **Files** app, where **GT3 Revisited** is listed with the other places
  (Internal storage, Downloads). Unzipped mod folders can be copied into
  `mods/` there.
- Cross turns the selected mod on or off. **Remove** (Square) deletes its
  folder after asking (it moves to `mods-removed/` first and is deleted from
  there while the game goes on).
- The list is read again when you come back to the game from another app.

What a .zip may hold:

- One mod or several. A mod is a folder with a `mod.ini`. A .zip without any
  `mod.ini` is one mod when its top level, or its only top folder, has
  `files/`, `cars/`, `makers/`, `events/`, `textures/`, `shaders/` or `replacements/`.
- A copy of PCSX2's `textures` folder, without any `mod.ini`: each
  `textures/<serial>/` holding a `replacements/` folder installs as the mod
  `mods/<serial>/` (see "PCSX2 texture packs"), and so does a `<serial>/`
  holding `replacements/` inside the .zip's only top folder. Only
  `replacements/` is unpacked: PCSX2's `dumps/` beside it is left out.
- Each mod installs as `mods/<its folder's name>/`. A mod whose `mod.ini` is
  at the top of the .zip is named after the .zip file.
- Anything beside the mods (a README at the top, `__MACOSX/`) is left out.
- A mod already installed under the same name is replaced, after asking: its
  folder is deleted first, with any changes made to it.
- Standard (Deflate) or uncompressed .zip files only. Password-protected
  archives, other compression methods and paths leading out of the folder
  (`..`, absolute paths) are refused, and nothing changes until the whole
  archive has unpacked.
- Names with accents or other letters outside English come out as the .zip
  means them: UTF-8 where it marks them so (or keeps a Unicode copy of the
  name), else the DOS code page Windows' own compressed folders write (437).
  A name marked UTF-8 that is not is refused.

To share a mod, zip its folder (`my_mod/` with its `mod.ini` inside).

## Lua overlays

In **Mods**, select the mod and open **Settings**. Turn on the feature you want, such as
**Show during races** for TV Timing. Choose **Save changes**. Installation alone leaves it off. Only turn on code
from authors you trust. The [overlay guide](OVERLAYS.md) covers the settings, race data,
offline cameras and results, and examples. Online, the host's **Race display mods** rule defaults to **Off**.
Choose **Player only** for instruments and lap timing or **Full** to allow radar, standings and race events as well.

## Installed mod settings

Select a mod in **Mods** and choose **Settings** below its details.
With a compatible mod highlighted, **L2** (keyboard **Z**) opens the same editor
directly. This works offline for local ZIPs, copied folders and RecompLauncher
installs. It does not require a GameBanana listing or change launcher records.

Status and script approval apply to this disc. Priority and mod options apply to all discs in
this profile. Use left/right to adjust the selected value. Open a dropdown
to choose one option. Switches are independent. Tap or drag a slider, use
minus and plus, or select the number to enter an exact value.

Gold values with dots differ from the defaults, even after saving. Highlight
a setting and press **L2** (keyboard **Z**) to restore just that value.
For pointer input, use **Default** on the number keyboard, **Reset to default**
in the dropdown, or flip the switch back.

**Reset all to defaults** (Square or **S**) asks for confirmation with **Cancel**
selected. Cancel or Back keeps your edits. Confirming resets priority and all
options for this mod in the draft. Status and script approval stay as selected. **Save changes**
(Start) applies the draft. **Cancel** in the editor discards it. Both return
to the previous page. The game writes priority and option values to the mod's
`mod.ini`. An external installer may replace this file.

GameBanana updates keep your adjustments and refresh the defaults from the new
package. For priority and legacy shader parameters, the game remembers the
values in the current `mod.ini` before your first edit. An external change to
that file starts a new baseline. Earlier values cannot be recovered this way.

## Author-defined settings

Any mod can declare controls in `mod.ini`. A setting takes effect when a
content rule, shader, Lua script or native loader uses it. For a working shader example,
see [Film Finish](../examples/mods/film_finish). Install its whole folder to try it.

```ini
[settings.badges]
type = toggle
label = Door badges
description = Show sponsor badges on the doors.
default = on

[settings.style]
type = choice
label = Paint style
options = Classic, Modern, Race
default = Classic

[settings.glow]
type = slider
label = Glow intensity
min = 0
max = 1
step = 0.05
default = 0.65
shader = glowAmount

[settings.requires]
files/graphics/badges.bin = badges:on
cars/classic.ini = style:Classic
cars/modern.ini = style:Modern
cars/race.ini = style:Race
```

- Use a stable section ID after `settings.` with 1–48 letters (A–Z, a–z),
  digits, hyphens or underscores. Reserve `requires` for content rules. Each mod can have up to 64 settings. Give each a
  `type` and a `default`. Optional `label` and `description` allow 80 and
  320 UTF-8 bytes respectively. Keep them on one line. Semicolons and hash
  signs start comments.
- A `toggle` takes `on` or `off`. A `choice` selects one of 2–16 distinct,
  comma-separated names, each up to 48 bytes. Keep names stable across releases.
  The menu reserves `Reset to default`. Use independent toggles for options
  that can be combined.
- A `slider` needs a minimum, maximum and positive step. Use a step of at
  least 0.000001 that divides the range into 1–10,000 equal intervals.
  The default must fall on a step. Numeric limits are −1 billion to 1 billion.
- Omit `value` when publishing. The game writes it into the setting's section
  on edit. It leaves the declared default intact. In-game updates carry forward
  nondefault values by ID when the type and value are still valid. An incompatible
  update stops before replacement. Reset that setting and save, or back up the
  mod before replacing it yourself.
- Optional `[settings.requires]` rules match exact, case-sensitive paths from
  the mod root with forward slashes. The example paths are illustrative.
  Each listed file loads only when its setting matches the stated value.
  Multiple rules for a path must all match. Rules filter files already supported
  by the game under `files/`, `cars/`, `makers/`, `courses/`, `events/`,
  `liveries/`, `wheels/`, `textures/`, `replacements/` or `shaders/`.
  They cannot open new paths or run commands. Restart the game if the content
  was already loaded.
- An optional `sound` binds a slider to one [sound effect](#sound-effect-volume).
  The slider value is a percentage from 0 to 100.
- An optional `shader` names a parameter for the mod's shader passes. Switches
  supply 0 or 1, choices supply their zero-based index and sliders supply their
  number. Keep the option order aligned with the shader. The limit of 16
  parameters includes existing `[shader.parameters]` entries. Use unique names.
  Existing shader packages can keep their parameters, values and comments.
- The earlier `[setting.id]` spelling remains readable. Declare each ID only
  once. Use `[settings.id]` in new packages. An omitted toggle default means
  off and an omitted slider step means 1.

### Reading settings in Lua

An approved script receives its own table named `settings`. Toggles are Lua
booleans, sliders are numbers (integers for whole values) and choices are
strings containing the selected name. Use the stable key, even if the label
changes. For the declarations above, the script reads three values.

```lua
local show_badges = settings.badges
local race_paint = settings.style == "Race"
local glow = settings.glow
```

Use `settings["show-rpm"]` for a key containing a hyphen. Writing to the
table changes only that script's copy. Save through Mod settings to change
the profile. The game reloads the overlay when its settings change.
Priority, raw shader parameters, approval and other mods' values stay private.
An option with a `shader` binding can feed both Lua and the shader.
See [Shift Gauge](../examples/mods/shift_gauge) and the
[Lua overlay guide](../docs/OVERLAYS.md).

## Sound effect volume

For a fixed mix, put gains in `mod.ini`. A gain of 0 mutes a sound, 0.5 halves
its amplitude and 1 preserves the original level. For example, to mute the
gearbox and turn down tire squeal, use the following settings.

```ini
[sound_effects]
turbine2 = 0
on_skill = 0.5
```

To give the player control in **Mods → Settings**, declare a percentage slider
instead. The setting ID can differ from the effect name.

```ini
[settings.gearbox]
type = slider
label = Gearbox whine (%)
sound = turbine2
min = 0
max = 100
step = 1
default = 100
```

Use `gt3tool se game.iso` for the disc's exact effect names. The additional
keys are `engine`, `exhaust` and `wind`. Electric cars use engine and exhaust
for the motor and inverter. A name that the game never plays has no effect.
Only one slider per mod can control a given sound. It overrides a fixed gain in
the same mod. The highest-priority active mod wins for each sound, using the
usual folder order for ties. Gains apply when sound banks load, so restart the
game if the old mix is still playing. Music and overall volume stay under the
game's normal audio controls.

## GameBanana mods

Open **Mods → Browse Mods** (R2, or **Mod tools** on small screens) to load the
[GT3 Revisited catalog](https://gamebanana.com/games/26834). The game makes no
GameBanana requests at startup. The catalog excludes rated content. Use **Sort**
for popular, new or recently updated submissions.

Select a category on the left to filter the cards. A parent category includes
its subcategories. The numbers count visible mods before search. A zero means
the category is available for new submissions. **Refresh** loads the latest
categories and mods for this game. If the category list is unavailable, you
can still browse categories found in the mod listings.

Use the search field or press Square to search the current category by title
or author. **Clear** removes the search. With a controller, press Left from the
first column for categories and Right to enter the results. Use L1 and R1 to
change pages or select **Previous** and **Next**. Select a card for screenshots,
files, credits and notes. Press Right to scroll the description and Left to
return to the files, or swipe either pane.

Pick the ZIP for your disc and game version. **Download & review** checks the
current scan, downloads to temporary storage and previews the destination under
`mods/`. Review the folders before confirming. Back cancels the operation.
Pending scans, unsupported formats and unsafe archives cannot be installed here.
**Open on GameBanana** opens the author's submission in your usual browser.
A clean scan cannot guarantee that a mod will work. Back up saves before testing.

After installation, select **Mod settings** on the submission. For a single
mod, you can also use **Settings** on the card or press **L2** (keyboard **Z**).
For a bundle, open the submission and choose a folder. Opening settings keeps
the current status. **R2** (keyboard **C**) on the card or settings row switches
the mod on or off immediately. For a standalone Lua mod, R2 opens settings
so you can review its permissions. A pack's status switch never grants script access.

This opens the [installed mod editor](#installed-mod-settings). The browser
also checks that the installation still matches its record. Manage external
or edited folders in **Mods**.

Return to **Mods** to reorder or remove a mod. ZIP import
and local management work offline. To look for newer files, choose **Check for
updates**, open the submission and review the new file. Check its description
before changing variants. The game keeps the existing folder for single-mod
updates, preserving per-disc preferences, priority and compatible mod settings.
If the contents changed locally or an update changes the package layout, back up
your edits and resolve the conflict before reinstalling.

Authors can expose numeric shader controls with `[shader.parameters]` in
`mod.ini`. An inline comment after a semicolon explains the selected value.
For example, `strength = 0.5  ; 0 for no effect, 1 for full strength`.
The game reads up to 16 parameters. The browser does not run setup scripts.

### Using RecompLauncher

In Easy Setup, choose your ISO or CHD. The launcher passes it to the game on each
start, overriding the last disc. GT3 and Gran Turismo Concept share one launcher
profile. Choose the disc for the game you want to play. For a modified disc with a
custom serial, skip Easy Setup and select the image in the game.

Desktop backups and cloud saves cover saves, replays and config.ini in the default
profile. Keep the default save folder for sync. A custom save folder outside the
profile needs its own backup.

Regular updates keep the same profile. When moving to a separate recomp, keep both
installs until you verify your progress. RecompLauncher 0.95 Beta 3's **Switch
Completely** can only transfer a single save location. This game uses several.

In RecompLauncher 0.95 Beta 3 on desktop, install **GameBanana** under **Settings →
Plugins → Get Plugins** to browse and update mods. Android only lists installed mods.
If you enable automatic updates, let the launcher manage those mods and avoid
installing the same submission in the game.

RecompLauncher uses its folder loader and the same `{data}/mods` directory as
the game in the selected profile. The launcher sets `RECOMPLAUNCHER_DATA`.
With `RECOMPLAUNCHER=1` the launcher manages game updates and Browse Mods remains
available. Standalone profiles use the regular game data folder. Developer data
directory overrides take precedence, so clear them when testing launcher profiles.

Use one installer per submission. The game records its installs separately in
`gamebanana/26834/<submission>.json` under the profile. It checks recorded
folders against disk before updating. A launcher install can have the submission
title and a suffix such as `(2)` instead of the ZIP name. A matching title is a
possible conflict, never proof of ownership. Reopen Mods after external changes.
Update or remove external copies in the installer that created them. The game
doesn't change launcher records. RecompLauncher can create a second copy after
an in-game install. Disable duplicates, back up edits and remove the extra copy
through its original installer before switching.

### Publishing a compatible ZIP

See [Publish your mod](#publish-your-mod) for ZIP examples, categories and the upload form.

The launcher finds the shallowest folder containing
`mod.ini` or a supported content folder such as `shaders/`. Keep one mod per
archive so the launcher can identify it unambiguously. The in-game importer
also accepts supported manifestless layouts, and may derive the folder from the
ZIP basename. Keep that basename stable. Use a separate ZIP per variant. Avoid
executables, native plug-ins, links, absolute paths and external folder references.
The browser limits downloads to 512 MiB, expanded contents to 2 GiB and archives
to 30,000 entries. Very large individual files or extreme compression can also
prevent installation.

## Layout

Mods live in `mods/` in the user data folder (the Mods screen shows where;
**Open folder** opens it):

```
mods/
  my_mod/
    mod.ini
    cars/
      my_car.ini                   <- a new car (see "Adding cars")
    makers/
      my_maker.ini                 <- a new maker with a dealer (see "Dealers and makers")
    events/
      my_event.ini                 <- a GT Mode event (see "Adding events")
    wheels/
      my_rim.ini                   <- a new wheel at the wheel shop (see "Adding wheels")
    liveries/
      sunday_blue.ini              <- a new paint colour for a car (see "Paint colours")
      sunday_cup_12/               <- a livery: livery.ini and its pictures (see "Liveries")
    files/
      menu/license_bg.img          <- replaces this file from GT3.VOL
      bgm/race_a05.ads             <- replaces a music track
      music/dealer-01.flac         <- your own recording of a menu tune (see "Menu music")
    textures/
      tyres/tread-0123456789abcdef.png  <- replaces the texture with this key (see "Texture packs")
    shaders/
      look.glsl                    <- a post-process pass over the 3D picture (see "Shader mods")
```

Paths under `files/` mirror the paths inside GT3.VOL, which you can see with
the in-app **Asset browser** or `gt3tool ls <iso> [dir]`. In the browser,
files supplied by a mod are shown in green with the mod's name as their
source. Files are stored **uncompressed**: even if the disc stores an entry
gzip-compressed, the replacement is the plain file (what `gt3tool extract`
produces).

`mod.ini`:

```ini
[mod]
name = Better License Backdrop
version = 1.0
author = you
description = Replaces the license test background.
priority = 10        ; higher wins when two mods provide the same file
discs = eu           ; optional: the discs it is for (below); absent: every disc
```

A new mod is enabled. Enable or disable mods from the Mods screen. Each disc
keeps its own choices: they are stored in `config.ini` under `[mods.<disc key>]`
(`[mods.us]`, `[mods.eu]`, `[mods.SCEF-50294]`; disc keys: [COMPATIBILITY](COMPATIBILITY.md#the-disc-library)),
and a disc without a choice for a mod yet takes the one under `[mods]`, where
earlier versions kept them.

`discs` names the discs a mod is made for, separated by commas: disc keys (`us`,
`eu`, `jp`, or a serial of its own such as `SCEF-50294`) or serials, written
either way (`SCES_502.94` or `SCES-50294`). A serial names one release (`PBPX-95503`
is NTSC-U 1.10, not 1.00); `eu` means the PAL releases only, not a modified disc
under a serial of its own. A `!` leaves a disc out: `discs = !SCES-50858` is every disc but that one. On other discs the mod stays off, and the Mods screen
says which discs it is for. Give `files/` mods a `discs` line: a file replaced
for one release can break another disc (a PAL car list on a modified PAL disc
with cars of its own). Texture packs and mod cars rarely need one: a texture is
only replaced where its pixels are the same, and a mod car whose donor isn't on
the disc doesn't load.

## Workflow

```bash
gt3tool extract game.iso menu/license_bg.img work/
```
```bash
gt3tool tex game.iso menu/license_bg.img work/png/
```

Edit, re-encode and drop the result into `mods/<id>/files/...`. Then use
`gt3r --browse menu/license_bg.img` to check it quickly.

For textures, a texture pack (below) is easier: plain PNG pictures at any size, no PS2 formats.

## Texture packs

A mod's `textures/` folder holds PNG pictures that replace the game's textures as the game
loads them: car bodies and wheels, courses, prize models, menus, the race HUD and course map,
the game's fonts and the race effects (sparks, tyre smoke, the sun's glare, wet-road streaks,
course billboards). Each replacement can be up to 8192 pixels on either side and contain up to
16,777,216 pixels in total. Both 8192 × 2048 and 4096 × 4096 fit. For a PCSX2 replacement of
part of a texture, these limits also apply to the whole texture at the replacement's scale.
A texture keeps its place and size on screen.

**Quick start.**

1. On the Mods screen, **Save textures**. The pictures go to `texture-dump/<serial>/` in the
   user data folder. The game never loads from there.
2. In `mods/`, make a folder for your pack with a `textures/` folder in it:
   `mods/my_textures/textures/`. That folder is a mod already: `mod.ini` is optional, and a new
   mod is enabled.
3. Copy in only the pictures you change, keeping the key at the end of each name. Every
   picture in an enabled pack is read, changed or not, so don't copy the whole dump.
4. Edit them, then restart the game, or come back to it from your editor with the Mods screen
   open: the game reads the mods folder again then. What loads next (a race, a menu page)
   shows your pictures.

**Names.** Each texture has a key, 16 hex digits made from its pixels. A picture replaces the
texture whose key its file name ends in, after `-`, `_`, `.` or a space:
`0123456789abcdef.png`, `tread-0123456789abcdef.png`. The rest of the name, and any folders
under `textures/`, are yours to choose. When two enabled mods replace the same texture, the
higher `priority` wins.

**Getting the textures.**

- **Save textures** on the Mods screen saves every texture of the disc, each once, as a PNG
  named with its key, in `texture-dump/<serial>/` in the user data folder: one folder per game
  file (`cars/day/am0006/`, `menu/US/gt_mode3.pmb/`...). It takes a minute or two and about
  400 MB. `textures.txt` there lists every key with each file and texture that uses it, so a
  texture shared by several files (saved under the first) can be found from the others.
- The **Asset browser** (Developer tools) shows each texture's key, whether it animates, and
  the mod replacing it; **Square** saves the open file's textures into the same folder.
- `gt3tool tex-dump <iso> <outdir> [prefix]` saves them from the command line;
  `gt3tool tex-keys <iso> <vol-path>` lists a file's keys (`anim` after the animated ones).

Copy a saved picture into your mod's `textures/`, keep the key at the end of its name, and edit
or upscale it.

**Good to know:**

- Car colours: the textures a paint colour changes are saved once per colour (`-paint3` in the
  name), each with its own key; the rest are saved once.
- Cars have two models: the menus' (`menu/cars/`, `menu/wheel/`) and the race's (`cars/`,
  `wheel/`), with mostly different textures, each with its own key. A body or wheel picture changes
  only the models that use that texture (`textures.txt` lists them).
- Tires: each tire's picture is in the race files (`tire/`, `cars/`: 128x64) and in the menu files
  (`menu/tire/`, `menu/cars/`: 256x128), the tread in the top half and the sidewall below. A
  picture for either one shows in both places; with a picture for each, each shows its own (with
  "Showroom wheels in races" on, close cars in races use the menus').
- Animated textures (course lights and signs that change colour) are saved with their first
  colours and `-anim` in the name (`set2-14-anim-0123456789abcdef.png`; `textures.txt` too). A
  replaced one shows the picture and no longer animates, so leave them out of a pack (an
  upscale script can skip names with `-anim` in them) unless a still picture is what you want.
- Alpha 255 is opaque (the game's 0x80 is saved as 255).
- A change applies to what loads next: a race, a menu page, a model in a viewer.
- Movies, and the images the game composes while it runs (text set into video memory, screen
  copies), are not textures of the disc. Movies can be replaced as files through `files/`.

For tool makers, the key: FNV-1a (64-bit) over 32-bit little-endian words (the width, the
height, then the texels row by row as RGBA8 with R in the low byte), finished with SplitMix64's
mix (`h ^= h >> 30; h *= 0xBF58476D1CE4E5B9; h ^= h >> 27; h *= 0x94D049BB133111EB;
h ^= h >> 31`). The pixels are the whole texture as `gtm1::decode_texture_set` decodes it: its
full TEX0 size, the CLUT offset (CSA) applied, a car paint's palette, palette animations at
their start (`src/formats/texture_pack.h`).

### PCSX2 texture packs

Choose **PCSX2 pack** on the Mods screen to register a pack at its existing
location. Pick the serial folder (the one containing `replacements/`), the
replacements folder itself, or its PCSX2 textures parent. A pack placed at
`mods/<name>/replacements/` also works, and **Install from .zip** puts a .zip of
PCSX2's `textures/<serial>/` folders there. Keep the source folder available
while the mod is enabled. Removing the registration leaves the source files in place.

Both PCSX2's current picture names and its older ones (a packed region field) are
recognized. The game lists the pack's pictures when it reads the mods folder (at
start, and on coming back to the Mods screen) and reads each picture the first
time its texture loads. A registered pack is listed in full once; its mod's folder
then keeps the list (`pcsx2-pictures.txt`), which later starts use straight away
while the pack is listed again in the background. Pictures added to or removed
from the pack are used once that listing is done. Where two mods replace the same texture, the higher
priority wins, whichever kind of picture each has; within one mod, a native
picture wins. A PCSX2 picture that does not fit its texture gives way to the next
one down. Pictures of what the game draws or changes while it runs may have no
texture here to replace.

The names (`src/formats/pcsx2_textures.h`, `pcsx2_name`) are
`<texels>[-<palette>][-r<w>x<h>]-<format>`, each hash XXH3 64-bit in lower-case hex: the
texture's video memory blocks a row at a time (its texels, one byte each for indexed formats,
for a texture smaller than a block or one whose width its REGION_CLAMP cuts), the palette's 16
or 256 colors, the size of each axis its REGION_CLAMP cuts (0 for an axis left whole), and
TEX0's PSM, TW and TH. They were checked against PCSX2's dumps of 4-bit and 8-bit textures.

The direct loader skips:

- pictures without a matching texture on the disc;
- textures of another release where they differ from the disc in use;
- DDS pictures (PNG only), and mipmap levels (`-mip1`...: the game makes its own).

PCSX2's alpha (128 = opaque) is converted. A picture of part of a texture (PCSX2's
`r<width>x<height>` names) is placed into a picture of the whole texture at the same scale.

From the command line: `gt3tool tex-pcsx2 <iso> <PCSX2 textures/<serial> folder> <mod dir>`.

## Shader mods

A shader mod draws its own passes over the finished 3D picture: a colour grade, a
sharpen, a glow, a vignette. Each pass is a fragment shader in GLSL, compiled when
the game loads it, so the same file works on every platform (Vulkan, Metal and
OpenGL ES). Nothing else is needed: no injector and no tools.

```
mods/
  vivid_look/
    mod.ini
    shaders/
      vivid.glsl
```

```ini
[mod]
name = Vivid look
version = 1.0

[shader]
passes = vivid.glsl          ; in shaders/, drawn in this order

[shader.parameters]
saturation = 1.25            ; any number; the passes read it by name
vignette = 0.25
```

Without a `passes` line, every `shaders/*.glsl` is drawn, in file-name order. A pass
reads the picture the pass before it drew, so several passes make one effect (a blur
across, then down). With several shader mods on, their passes run one after another,
the mods from the lowest `priority` up.

A pass is the body of a fragment shader: write `main()` and the functions it uses,
without a `#version` line or any `in`, `out` or `uniform` declaration. The game puts
these before it:

| Name | What it is |
|---|---|
| `gt_uv` | `vec2`: where the pixel is in the picture, 0..1, (0, 0) at the top left |
| `gt_out` | `vec4`: the colour the pass writes (its alpha is not used) |
| `gt_input(uv)` | the picture the pass before drew (for the first pass: the game's), filtered, `uv` 0..1 |
| `gt_scene(uv)` | the game's own picture, before any pass |
| `gt_input_texel(ivec2)`, `gt_scene_texel(ivec2)` | one pixel of those, unfiltered (clamped to the edges) |
| `gt_depth(uv)` | `float`, linear depth along the camera's forward axis in scene units (metres in a race) |
| `gt_depth_raw(uv)` | `float`, reversed Z from 1 at the near plane to 0 at the far plane or where nothing wrote depth |
| `gt_has_depth` | `bool`, true when the chain has a depth texture for this view |
| `gt_resolution` | `vec2`: the picture's size in pixels |
| `gt_texel_size` | `vec2`: 1 / `gt_resolution` |
| `gt_time` | `float`: seconds since the passes were loaded |
| `gt_frame` | `int`: frames since then |
| `gt_frame_seconds` | `float`: how long the last frame took |
| each parameter | `float`: its value from `[shader.parameters]` (up to 16 a mod) |

```glsl
// vivid.glsl
void main() {
    vec3 c = gt_input(gt_uv).rgb;
    float luma = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = mix(vec3(luma), c, saturation);
    vec2 d = (gt_uv - 0.5) * vec2(gt_resolution.x / gt_resolution.y, 1.0);
    c *= 1.0 - vignette * smoothstep(0.35, 1.0, length(d));
    gt_out = vec4(clamp(c, 0.0, 1.0), 1.0);
}
```

See [Vivid look](../examples/mods/vivid_look), [Soft glow](../examples/mods/soft_glow)
(two passes) and [Distance fog](../examples/mods/distance_fog) for complete examples.

The compiler identifies the inputs each pass actually reads. A helper never
called from main adds no work. An input inside a runtime branch still counts.
The renderer skips a state pass if no working colour pass reads its values.
Ordinary colour passes need no extra scene draw, history copy or camera data.

### Surface inputs

On supported Metal and Vulkan views, sampling a surface helper requests
one geometry pass when Cinema hasn't already produced the data. This keeps
the original colour processing. The four auxiliary targets cost roughly
20–24 bytes per pixel before driver buffering. While pipelines warm up or
on unsupported devices, check the availability flags. With data available, `gt_has_masks`, `gt_has_normals` and
`gt_has_motion_vectors` are true. Test them before use. Checking availability
alone requests no textures. All helpers take normalized scene UVs.

- `gt_normal(uv)` gives a view-space vec3. `gt_motion_vector(uv)` gives
  current minus previous UV, clamped to ±0.2 per axis, zero on the first view.
- `gt_car_mask`, `gt_glass_mask`, `gt_road_mask` and `gt_scenery_mask`
  return 0 or 1. Glass is part of the car. Road is estimated from slope
  and colour, so some concrete can count as asphalt.
- `gt_material_class(uv)` returns approximately 0 for scenery or background,
  0.5 for road, 0.85 for matte car parts, 1 for paint and 2 for glass.
- `gt_sky_mask(uv)` independently uses clear depth as a sky estimate.

Missing inputs read zero. Transparent effects and overlays may leave the
underlying surface visible in these textures. Car classification depends on
the view tagging its cars. OpenGL ES lacks Cinema surface data.

### Persistent values

With an explicit `passes` list, add `state = adapt.glsl` under `[shader]`.
Keep this file out of the colour pass list. It runs first at 1×1 and writes
four values without replacing the colour input. For example, to ease focus
towards the centre distance in metres, encoded over a 100 m range:

```glsl
void main() {
    float target = clamp(gt_depth(vec2(0.5)) / 100.0, 0.0, 1.0);
    float weight = gt_has_state ? 1.0 - exp(-4.0 * gt_frame_seconds) : 1.0;
    gt_out = vec4(mix(gt_state().x, target, weight));
}
```

In the state pass `gt_state()` reads the previous frame. The package's other
passes read the new vec4. Missing state reads zero with `gt_has_state` false.
Storage is per view and package with the same resets as history. It uses
RGBA16F when `gt_state_is_float`, otherwise normalized RGBA8.

### Previous frame

`gt_previous_scene(uv)` reads the view before mods in the previous frame.
`gt_history(uv)` reads this package's final output from that frame, including
effects earlier in the chain. For trails, mix it with `gt_input(uv)`.
Both fall back to the current scene when unavailable. Check
`gt_has_previous_scene` and `gt_has_history` before blending. History resets
after a missed frame, resize, camera cut, seek or shader reload.

Only sampling requests storage. Each requested picture uses two RGBA8 textures
per view (about 63 MiB total at 4K). The previous scene is shared. Each view
limits these textures to 256 MiB, serving the scene first and mods in pass order.

### View and driving information

Each view supplies `gt_view_matrix`, `gt_projection_matrix`,
`gt_inverse_view_projection` (mat4, reversed Z from 0 to 1) and
`gt_camera_position` (world-space vec3). Use `gt_is_menu`, `gt_is_race`,
`gt_is_replay`, `gt_is_mirror` and `gt_is_photo_mode` to select effects.
Demos count as replays. The HUD and flat menu pages have no pass.

The driving views follow the camera's car, including split screen and replay
opponents. `gt_speed_kmh`, `gt_rpm`, `gt_throttle`, `gt_brake` and
`gt_steering` are floats (pedals 0–1, steering positive right), `gt_gear`
is an int. Unavailable values are zero. When `gt_has_car`, use the mat4
`gt_car_transform` (body to world) and vec3 `gt_car_position` (body origin).
`gt_camera_type` is an int (−1 unknown, 0 chase, 1 far chase, 2 bumper,
3 roof, 4 orbit, 5 TV, 6 custom). `gt_track_id` is the unsigned 32-bit
FNV-1a hash of the course label (e.g. `trialmt`), or 0 outside a race.

### Smaller intermediate passes

For a cheaper blur, list shader filenames (including the extension) under
`[shader.scale]` in mod.ini. Use 1 (default), 0.5, 0.25 or 0.125 per axis.
Dimensions round up. The last working pass of each mod always draws at full
size, so finish with a composite that adds the blur to `gt_scene(gt_uv)`.

```ini
[shader]
passes = horizontal.glsl, vertical.glsl, composite.glsl
[shader.scale]
horizontal.glsl = 0.25
vertical.glsl = 0.25
```

`gt_resolution` and `gt_texel_size` describe the original scene. Use
`gt_input_resolution` and `gt_input_texel_size` for the previous pass,
`gt_output_resolution` and `gt_output_texel_size` for the current pass.
UVs stay normalized. `gt_input_texel` takes pixels in the input image.

### Scene depth

Call either depth helper to request depth automatically. There is no setting in
`mod.ini`. Both use the same top-left UVs as `gt_scene` and read the nearest pixel,
clamped to the picture. For example, to fade distant scenery into fog while leaving
the sky alone, use

```glsl
void main() {
    gt_out = gt_input(gt_uv);
    if (!gt_has_depth || gt_depth_raw(gt_uv) == 0.0) return;
    float fog = smoothstep(40.0, 240.0, gt_depth(gt_uv));
    gt_out.rgb = mix(gt_out.rgb, vec3(0.75, 0.80, 0.85), fog * 0.55);
}
```

All passes share the original view's depth. Earlier mods, overlays and effects
such as motion blur can change the colour without changing depth. Transparent
surfaces that skip depth writes leave the depth of whatever is behind them.
If depth is unavailable, `gt_has_depth` is false and `gt_depth_raw` returns 0.

The game checks for depth reads at compile time. A read inside a runtime branch
still requests depth. Checking `gt_has_depth` alone costs no depth pass. With MSAA,
depth can cost one extra draw of the scene per view when the built-in effects
haven't already produced it. At edges, that single depth sample may cover a
different surface from some of the colour samples.

### Running shader mods

- The passes go over each 3D view: the race, its mirror, the replays and the 3D
  menus, including the cars in the garage and showrooms. You can preview a
  shader there without starting a race. The HUD and 2D menu pages keep their
  original colours. Photos, exported videos and screenshots show the passes.
- A parameter's name is letters, digits and `_`, not starting with a digit,
  `gl_` or `gt_`. In the pass it stands for the value, so don't declare a
  variable of the same name.
- A pass that does not compile is left out and the others are drawn. The Mods
  screen shows its first error (the log has all of them), with the file's own
  line numbers.
- The passes are compiled while the game opens, with the other shaders ("Building
  shaders"); turning a shader mod on or off on the Mods screen compiles them again.
- Each pass costs a draw at its chosen resolution, plus what its own code does: a
  simple grade is a fraction of a millisecond on a computer, more on a phone. A
  blur that reads many pixels for each one costs more.

## Exporting models

The **Car viewer** and **Course viewer** (Developer tools) save the model shown as binary
glTF with **R2** (C on the keyboard): `exports/cars/<model>.glb` or
`exports/courses/<course>.glb` in the user data folder, at the level of detail shown (all
levels: one node per level). Blender (File > Import > glTF 2.0) and most 3D programs open it.

The file has glTF's axes (+Y up, the model facing +Z, metres), every texture embedded as PNG,
the vertex colours (course scenery is lit by them: its materials are unlit,
`KHR_materials_unlit`), and a node per mesh (a car's body, each wheel and tyre).

A car is exported whole, as the game draws it, and loads back as a mod car's body exactly as
it was: the same surfaces, textures, lighting and reflections. It stands on the ground, as the
game's menus show it: the glTF's origin is on the ground, which is where a mod car's body
starts (see "Car models"). Every pass is kept: the `env_` materials are the car's reflection
passes, copies of the surfaces they shine on, each with the car's own reflection weights, and
the other passes drawn over surfaces (such as the windows' depth passes) are kept too. The
wheel and tyre nodes are marked as the car's wheels, and a mod car's body leaves them out: the
car draws its own wheels (see "Adding wheels"), so you don't need to delete them. Material names follow
the car model loader's, so an exported body, edited, can come back as a mod car's own body. If
you change the body's shape, change or delete the `env_` surfaces with it: a file without them
gets the reflection passes the game makes for `paint`, `glass` and `chrome` materials instead.
Each material also carries the game's own draw state as custom properties (`gt3r`: its flags,
alpha reference, lighting, reflection pass...), and the game reads them back; docs/formats/gltf.md lists them.

From the command line: `gt3tool model <iso> <vol-path> <outdir> --gltf` (cars, wheels, prize
models) writes `<outdir>/<name>.glb`, a single binary glTF file with its textures inside, the
file mod cars and mod wheels read (it also writes an OBJ of the model with its textures as
PNGs, for other programs).

**Whole courses**: `gt3tool course-obj <iso> <vol-path> <outdir> glb` writes `<course>.glb`
with everything the course draws, each model in a group of its own: the scenery, the scenery of
the cars' reflections, the backdrop, the skies, the licence driving line and the road
reflection's mirrored scenery and mask. Every pass is kept (the road sheen, reflections, the
masks that switch the sheen off), and the course file's other sections (lighting and fog, the
road, the AI lines, the cameras...) travel inside the file unchanged. A course with a road
reflection also gets `<course>.ini` with its settings (`[road_reflection]`: picture size, blur,
blend, color and gain...). Read back, the course is the one exported, down to every texture,
vertex color and draw setting. The moving parts (waving flags, spinning wheels, flip-book
crowds) are one glTF animation that Blender plays (set the end frame to its length): scale it
to make them all faster or slower, or change an animator's `speed` in the custom properties. Each texture color animation's colors are a small picture on a quad below the
course (a row per frame) that you can paint. docs/formats/gltf.md describes the file.

In Blender's glTF export (File > Export > glTF 2.0), set:

- **Format**: **glTF Binary (.glb)**, the default (the game reads `.glb` only);
- **Include > Custom Properties** ticked (or the draw settings, the course's other sections and
  the layout's numbers are lost, and the materials fall back to what glTF itself says);
- **Data > Mesh > Attributes** ticked (the moving parts' second key frames, the exact vertex
  colors, texture coordinates and normals, and the road's and layout's numbers);
- **Data > Mesh > Use Vertex Color**: **Active** (otherwise Blender writes white for many
  surfaces' vertex colors);
- **Data > Mesh > Loose Edges** ticked (the walls, checkpoint lines and AI lines: without it
  Blender leaves them out, and `course-import` refuses the file rather than build the course
  without them).

Opened and exported again that way, the course reads back as it was apart from what you
changed, byte for byte: the same triangles, colors, textures and draw settings (Blender only lays
the meshes out differently; the file's own attributes give back the values Blender rounds).
Texture wrap and filter settings come from the course's custom properties (`textures` on each
layer), since Blender does not keep them. `tools/blender_course_round_trip.py` does that export
from the command line (`blender -b --python tools/blender_course_round_trip.py -- in.glb out.glb`).

A surface's **roughness** sets the road reflection of a course you make: 0 reflects fully,
0.5 (Blender's default) and above not at all, and a roughness texture sets it per texel. The
game mirrors the rest of the scenery below those surfaces for the reflection.

**Back to a course file**: `gt3tool course-import <iso> <course.glb> <mod>/files/courses/US/<course>`
turns an exported course, edited, into a course file of the game's own format, which a mod's
`files/` folder puts in place of the disc's (see "Layout"), or, under a label of your own with a
`courses/<label>.ini`, lists next to the disc's courses (see "Adding courses"). Each layer is made again from its
meshes and their draw settings (custom properties), the course's other sections come from the
file as they were, and every picture you changed goes into its texture. A texture takes its
picture's size (the power of two at or below each side, up to 1024), so a sharper picture
makes a sharper texture.

The course file is then measured against what the game loads: a texture set, a layer's sets
or the course's sets together using more of the PS2's video memory than the disc's own courses
do, or a file larger than the disc's largest, is reported as a warning, and the file is written
anyway (an emulator may load more than the PS2 does). A texture whose picture is larger than
the file holds (over 1024, or a side that is not a power of two) keeps the picture in the mod's
`textures/` folder (beside `files/`, as `<key>.png`, see "Texture packs"), so this game shows
the full picture.
`textures=<dir>` puts the pictures elsewhere.

**Road surfaces**: the `.glb`'s `road` layer holds the road's triangles, each surface a
material of its own name and color: `surface tarmac`, `surface curb`, `surface grass`,
`surface gravel`, `surface sand`, `surface dirt`, `surface paved` (others by number,
`surface 8`), followed by its flags (`pit`, `wet`, `covered`, `stripes`, others as
`0x4`): `surface grass wet`. To retype part of the road in Blender, select its faces in Edit
Mode and assign another of the layer's materials, or a copy of one renamed to the surface you
want (`surface gravel wet`). Export with **Data > Mesh > Attributes** ticked, so each vertex
keeps its place in the road. course-import then writes the new surfaces into the course's road.

**Reshaping the road**: move, add or delete the `road` layer's faces, and course-import builds
the course's road again around them (the cars drive on the new shape; the scenery is drawn from
its own layers, so reshape both together). New faces in a segment's mesh join that segment;
for a new stretch, make a mesh named `segment <n>` with a number past the last (or join the
faces to the nearest segment's mesh), and give its faces road materials. Where two stretches
meet, snap their vertices together (Blender: **Snap to Vertex**, then **Merge by Distance**
across the two): the game only lets a car pass between segments that share vertices. The
walls, checkpoints and start grid stay as the course has them. A course of your own can take
its road from such a `.glb` (`road = myroad.glb` in a recipe's `[parts]`, see "Course
recipes"). See docs/formats/gltf.md "Road".

Not yet read back from the `.glb`: textures that are not the course's own (new pictures under
new names), the course's lower-detail texture sets, and the color animations' painted colors.

## Exporting cars

A car from one of your discs can be exported whole, as a mod your other discs load: a Gran
Turismo Concept car in Gran Turismo 3, or a car one GT3 release has and another lacks. On the
**Car database** screen, open **Export**. Choose **Export car** (Start) for the selected car,
or **Export all disc cars** (R2) for every disc car, even with a search active. From the command line:

```bash
gt3tool car-export concept.iso r35_gtr_tmv_01 mods/
```
```bash
gt3tool car-export concept.iso all mods/
```

The cars go into one mod per disc, `mods/cars_<disc>/` (`cars_sces50858` for the European Tokyo-Geneva
disc). Its `mod.ini` says `discs = !<disc>`, so it stays off on the disc it came from and is on
everywhere else. Each car's label gets the disc's suffix (`r35_gtr_tmv_01_sces50858`), so an exported
car never replaces a car of the disc it is loaded on. A car brings everything it has on its disc:

| File | Holds |
|---|---|
| `cars/<label>.ini` | name, maker, year, price, category and its paints (the model's colour list, in order); a car file like any other, so `[dealer]`, `[arcade]` and `[raw.*]` work on it |
| `cars/<label>.records` | every database record of the car: the stock parts, the upgrade parts the shops sell (see "Tuning parts" below), the car record, and the shared records they use (steering, driving aids, tyre sizes and compounds). A shared record the other disc holds differently comes in under a label of the car's own |
| `files/cars/{day,eve,night}/<model>_<disc>`, `files/menu/cars/<model>_<disc>` | its models for races and the showroom, with their stock rims, lamps and camera points |
| `sounds/engine/<id>`, `sounds/<normal0-3, turbo0-3>/<id>` | its engine sounds |

**Tuning parts.** Gran Turismo Concept sells no tuning, so most of its cars have none of the parts
GT3's tune shop sells. The export gives such a car the shop of the most alike car on its disc that
has one: the same category, drive layout and aspiration, then the nearest power, weight and gear
count (a car with the same engine and chassis, such as the GT3 version of a Concept car, comes
first). Each part is fitted to the car: brakes in the ratio of the two cars' stock brakes, gearboxes
on its gear count and final drive, suspension kits scaled to its axle loads around its own ride
heights, tyres on its own sizes. Parts the car already has on its disc without a price keep their
values and take that car's price. The car's file names the car its shop came from. Cars exported
from a GT3 disc keep the shop they have (GT3's own cars without one, the F1 cars among them, stay
that way). `--shop=fill` gives every car without a shop one, `--shop=keep` none:

```bash
gt3tool car-export concept.iso all mods/ --shop=keep
```

The car then races on the physics of the disc it is loaded on. Gran Turismo Concept's longer chassis,
engine and gear records are cut to GT3's sizes (their added bytes are not read). What GT3 itself does
not have stays behind: a car with a stepless or automatic gearbox on its disc shifts as a manual one
in GT3 (its file says so in a comment). A maker GT3 has no dealer for (LEXUS, a few racing cars
without a maker) gets no dealer page: the car is in arcade mode and the quick race pickers, and joins
GT Mode once a mod adds the maker (see "Dealers and makers"). A car its disc gives no price is not
for sale.

The exported files are your disc's data: keep them for your own use. Online, an exported car is never
sent to another player.

## Adding cars

**Start from the example.** [`examples/mods/example_coupe`](../examples/mods/example_coupe/README.md)
is a complete car mod to copy: a car file with a comment on every value, its own
glTF body with materials named for the loader, a new maker with a dealer, dealer
pictures rendered with the game, the scripts that prepared the model, and the
`gt3tool modcar` results it was tuned to. Its second car,
`cars/gt3r_concept_coupe_e_24.ini`, is the same body as an electric car. Copy it into
your mods folder to try it, then rename it and change it into your own car.

A mod can add new cars as small text files in `mods/<id>/cars/<label>.ini`.
A car file contains only your own numbers (dimensions, weight, power, gearing,
tyre sizes). Everything it leaves out is borrowed at load time from a
**donor**, a car on the player's own disc: suspension geometry, steering, tyre
compounds, brakes, driving aids and, for now, the body shell. So a car mod never
contains anything taken from the game.

The loader (`src/game/data/mod_cars.*`) clones the donor's database records. That
includes the upgrade parts the shops sell: tyres, suspension kits, weight
reduction, brakes, LSD and, for engine cars, the engine parts. The clones get the
new car's labels, and the values from the file are written over them. The new
records go into the ordinary tables, so the car works wherever the engine
looks up a car by label: the physics, the race and the database screen. A mod
car bought in GT Mode finds its cloned upgrade parts in the tune shop.

```ini
[car]
label = tesla_model_y_perf_26  ; unique id: a-z, 0-9, _
name = Model Y Performance     ; the race results show it alone, without the maker
maker = TESLA                  ; a maker or tuner of the disc (NISSAN, NISMO, Spoon...), or a mod's (makers/*.ini)
year = 2026
price = 57490                  ; credits
category = production          ; production | race | rally
donor = legacy_gtb_96          ; required: a car on the disc (gt3tool car <iso> <label>)
model = sb0074                 ; optional: another body shell; default = the donor's
fit_body = yes                 ; stretch the borrowed shell to the dimensions below
driver_side = left             ; optional: left | right, the seat for VR's "Match the car" (default: read from the body)

[body]
weight_kg = 2033               ; curb weight (the game adds 120 kg for the driver)
front_weight_pct = 49
length_mm = 4796
width_mm = 1921
height_mm = 1610
wheelbase_mm = 2890
front_track_mm = 1646
rear_track_mm = 1630
cd = 0.23
frontal_area_m2 = 2.6
ride_height_mm = 140           ; optional (stock suspension setting)
scale_suspension = yes         ; springs, dampers and bars scaled by axle load vs the donor
scale_brakes = yes             ; brake torque scaled by weight vs the donor

[powertrain]
type = electric                ; electric | engine
power_kw = 460                 ; or power_hp: power of the curve
rated_kw = 380                 ; optional: shown in the specs when it differs from the curve
torque_nm = 695                ; or torque_lbft; at the motor (or crank)
max_rpm = 16850                ; motor limit: top speed = this through the reduction
; curve = 0:695 5000:695 ...   ; optional explicit torque curve, rpm:Nm (up to 16 points)
; base_rpm = 5200              ; electric: where full torque ends (default power / torque)
output_pct = 109               ; hidden output factor, like GT3's own (R34 GT-R: 118)
regen_g = 0.2                  ; electric: one-pedal lift-off deceleration (default 0.2 g)
; regen_kw = 80                ; power limit (default: enough for regen_g up to 70 km/h, <= 70 % of power)
; regen_torque_nm = 170        ; motor torque instead of regen_g
layout = Dual Motor            ; display text
; engine cars: idle_rpm, sound_id (a disc engine sound bank), aspiration, displacement

[drivetrain]
drive = AWD                    ; FF | FR | MR | RR | AWD
front_torque_pct = 35          ; AWD: fixed front share (electric: one motor per axle)
gears = 9.04                   ; electric: the single reduction; engine: up to 7 ratios
; final_drive = 4.1
; reverse = 3.2

[tires]
front = 255/35R21              ; or `size = ...` for both axles
rear = 275/35R21               ; width and aspect in steps of 5 (as the disc stores them)
grip_pct = 98                  ; optional: the street compounds' grip, %

[sound]                        ; electric: the synthesised motor
whine_order = 1.15             ; pitch multiplier
whine_level = 1.0
inverter_level = 1.0

[dealer]                       ; GT Mode (all optional)
for_sale = yes                 ; sold at its maker's dealer for [car] price
description = ...              ; the dealer page's scrolling text
picture = images/my_car.png    ; 640x448 dealer picture (a car on a dark backdrop, like GT3's)
thumb = images/my_car_thumb.png ; 51x27 strip button (also the arcade car picker's icon)
logo = images/my_car_logo.png  ; 256x80 name artwork (default: the name in the menu font)

[arcade]                       ; arcade mode (all optional)
class = auto                   ; auto (by power-to-weight, as GT3 ranks garage cars), c, b, a, s, dirt or none
race_variant = auto            ; the class's race for stronger (0) or weaker (1) cars
level = 0                      ; arcade unlock level (0 = always open)

[reference]                    ; real-world figures; only `gt3tool modcar` reads these
zero_to_60_s = 3.3             ; magazine tests (1 ft rollout)
quarter_mile_s = 11.5
top_speed_kmh = 250
skidpad_g = 0.88               ; 300 ft skidpad, kept for reference (also: zero_to_100_s, brake_60_0_ft)

[raw.chassis]                  ; advanced: bytes of the car's own record in any table
0x1D = 120                     ; 0x30:u16 = 1000, 0x44:f32 = 2.1 (docs/formats/database.md)
```

For the car name logo in `[dealer]`, use a transparent PNG with a **3.2:1**
canvas. The 256 × 80 example and the dealer's 320 × 100 logo area have
the same proportions. For sharper artwork on high-resolution displays,
export at 1024 × 320 from a high-resolution source. The menu PNG decoder
accepts up to 8192 pixels per side.

Keep the lettering in proportion and add transparent padding to fit the
canvas. For example, when adapting a 252 × 90 logo from GT4, add 18 pixels
on each side to make it 288 × 90. A 768 × 240 logo already fits GT3.

In arcade mode, a mod car appears at the end of its class's car list. It is
drawn in the turning showroom, with its own specs and its `[paints]` colors,
and races against that class's opponents. The icon strip shows its
`[dealer] thumb`. It races on the same stock settings (gearing, output,
suspension) in arcade mode, quick races and `gt3tool modcar` as when it is
bought new in GT Mode.

Mods load in priority order. A later mod's car replaces an earlier one with the
same label, but a mod car can never replace a disc car. The Mods screen lists
each mod's cars, along with the reason any of them failed to load.

Save car and maker files as UTF-8. Names, makers, display texts, descriptions
and paint names may use accented letters: `maker = Citroën` joins the disc's
Citroën dealer. They are drawn with the game's fonts, Japanese text included; a
character those fonts can't draw shows as `?`.

### Dealers and makers

A car for sale appears at its maker's dealer in GT Mode, at its `price` in
credits. The price is stored like the disc's own car prices, so it follows the
game's money rules: the US and European versions show it as written, the
Japanese version shows every price, prize and starting balance 100 times
larger, a mod car's too (`price = 57490` costs 5,749,000 Cr. there). Write the
price you want a US or European player to pay. Without a `price` the car costs
what its donor costs on the player's disc. Selling a car pays a quarter of its
price, as for any car.

Where the car is sold:

- If a disc dealer already sells cars from that maker (FORD, CHEVROLET...), the
  car joins that dealer's page.
- A tuner's name (NISMO, Spoon, MUGEN, Mine's, Tom's: the maker name of
  the disc's own cars of that tuner) makes the car that tuner's, as the disc's
  own tuner cars are: the tuner's name in the menus, its maker's place on the
  dealer map. No dealer sells a tuner's cars, so the car joins its maker's
  dealer (NISSAN's for NISMO, HONDA's for Spoon) and the Mods screen says so.
- Otherwise a mod can add the maker in `mods/<id>/makers/<maker>.ini`. It gets a
  dealer on its region's page, after the disc's own dealers:

```ini
[maker]
name = TESLA                   ; matches the cars' [car] maker
region = us                    ; jp, us, gr, fr, it, uk, bel or aus
description = ...              ; the region page's scrolling text
icon = images/tesla_icon.png             ; 51x27 strip button
background = images/tesla_background.png ; 640x448 backdrop
logo = images/tesla_logo.png             ; 475x190 logo (transparent; default: the name)
```

A `maker` that neither the disc nor any enabled mod's `makers/*.ini` knows (a
typo, or a maker whose mod is off) leaves the car its donor's maker: it is sold
at the donor's dealer, and the Mods screen says so under the car. Names match
without regard to case, spaces, dashes, dots and underscores. An exported car
(`records`) keeps its own maker instead (see "Exporting cars").

These pages are the disc's own pages, extended in memory as the menus load
(`src/game/gt_mode_mods.cpp`, through `menu::flow::MenuPatches`). New entries
copy the position and animation of the page's first car or maker, then use the
mod's own pictures and text. Mods bundle every picture they show; text
is drawn with the game's fonts. The dealer showroom, the colour picker
(`[paints]`), buying the car and the garage work as they do for disc cars.

To make pictures with the game itself, render the car on flat magenta with no
UI, then key out the magenta:

```bash
GT3R_VIEWER="find=mod:my_car,clean=1,key=1,yaw=3.95,pitch=0.16,zoom=1.15" GT3R_VIEWER_PAINT=0 gt3r game.iso --screen cars --shot out.png
```

### Electric cars

GT3 has no electric cars, so `type = electric` switches on a few additions. Disc
cars never use them. The race runs GT3's own physics step, and an electric car
takes a path of its own through its engine, clutch and gearbox steps
(`ElectricDrive` in `src/sim/exact/car_record.h`, `tick_engine.cpp`); every other
part of the step (tyres, suspension, aids, the AI) is GT3's. The example mod's
Concept Coupe E (`examples/mods/example_coupe/cars/gt3r_concept_coupe_e_24.ini`) is a
complete electric car to start from.

- **Drive:** the motor drives the wheels directly through a single reduction.
  There is no idle, no clutch slip and no gear changes, and full torque is
  available from standstill. The default curve holds constant torque up to the
  base speed, then constant power, easing to 85 % at `max_rpm`. `max_rpm` also
  acts as the top-speed limiter: the drive fades out over its last 2 %. The car
  changes between forward and reverse only below 5 km/h. Asked for the other way
  above that (reverse while moving forward, or the accelerator while reversing),
  it brakes with the motor as if the pedal were up, then changes near standstill
  and drives off the other way. The HUD's tachometer
  has no red band and no shift light for it, since it never shifts.
- **AWD:** both axles get a fixed torque split (one motor per axle).
- **One-pedal driving:** lifting off brakes the car with the motor instead of
  engine braking: `regen_g` (default 0.2 g) at town speeds, power-limited at
  highway speeds like real cars. The regen fades in over the accelerator's first
  10 %, and eases off when the driven tyres slip past their best braking slip
  (as ABS does for the brakes), so on a slippery surface it slows the wheels
  without dragging them down. Below 5 km/h the friction brakes take over from it,
  and the car stops and holds while the accelerator is up.
- **Sound:** a motor whine and an inverter sound are synthesised as engine sound
  banks (`src/audio/motor_sound.*`). They play through the normal engine sound
  path: pitch follows the motor, the inverter sound swells under load, and
  Doppler and panning work as usual.
- **Replays and online:** the drive is not in the car's records, so a replay
  keeps its regen and a version of the drive in its data fingerprint. A replay,
  or a free run's ghost (played from its replay), of an electric car recorded by
  a game with another drive, or none, is refused rather than played
  differently. A whole-run ghost is not checked against the fingerprint (for any
  car). Online, a game without the drive builds the car on its donor's engine,
  so the lobby shows it as different there. Replays recorded before the drive
  existed still play on the donor's engine.

### Checking a car

```bash
gt3tool modcar game.iso mods/my_cars
```

The command loads each file and reports errors and warnings. It then prints the
resulting specs and test-drives the car on the game's own physics, on the
machine tests' course: 0-60 mph (standing start and with a 1 ft rollout, like
US magazine tests), 0-100 km/h, the quarter mile, top speed (GT3's top-speed
test, driven by the race's AI), 60-0 mph braking and lift-off deceleration,
each next to your `[reference]` figures. `disc:<label>` arguments run disc cars
through the same test for comparison. Fit `power_kw` to the quarter-mile trap
speed (top end) first, then `output_pct` to 0-60. GT3's physics loses a little
at speed (the disc Viper
traps ~5 mph under its magazine tests), so the curve power often ends up
10-15 % over the official rating. `rated_kw` keeps the rating on the specs
screen. To hear the motor sound, run
`gt3tool engine-wav game.iso ev:1.15 0 motor.wav`.

### Car models

By default a mod car uses its donor's body shell from the disc, stretched to
the car's real dimensions. Between the axles the shell scales by the wheelbase
ratio, so the arches land on the new wheel positions. The overhangs scale to
match the overall length, and width and height scale directly. The wheels and
tyres are built from the car's own tyre sizes and track.

A car can bring a body of its own instead, as a binary glTF file:

```ini
[model]
file = models/my_car.glb       ; relative to the mod folder
wheel = ozw004_b               ; optional: a rim from the disc (gt3r --browse wheel/) or a mod wheel's label (also wheel_front, wheel_rear)
tire = models/tire.png         ; optional: the tires' own picture (see "The tires' picture"; also tire_front, tire_rear)
lower_mm = 10                  ; optional: move the body down (negative = up) to fine-tune ride height

[paints]                       ; in menu order; applied to the paint materials (pictures: "Liveries")
Pearl White = #E9E9E6
Ultra Red = #9B1B22
```

`wheel` puts one rim on all four wheels. A car whose axles wear different rims
(a Formula 1 car's narrow front and wide rear rims) gives each axle its own:

```ini
[model]
wheel_front = my_front_rim     ; the front wheels
wheel_rear = my_rear_rim       ; the rear wheels
```

Either one takes the place of `wheel` on its axle only; an axle with neither
keeps the donor's rim. Each rim is sized to its own axle's tires (`[tires]
front` and `rear`). A wheel bought at the wheel shop goes on all four wheels,
as on any car. A rear rim the game cannot read leaves the donor's rim on the rear
wheels, and the log says so.

Online, a fitted wheel goes on all four wheels. Otherwise the car offers
both mod rims, front first. One prompt lists the rims you lack and their
combined download size. You can skip them and keep the rims available
locally. Older games that support only one download see the first offer.

GT3 keeps two kinds of model for each car: the menus' (dealers, garage, arcade
car select) with an empty cockpit, and the races' with the driver in, one for
each time of day. A mod car can do the same:

```ini
[model]
menu = models/my_car_menu.glb  ; dealers, garage, car select: no driver
race = models/my_car_race.glb  ; races: with the driver in
night = models/my_car_night.glb ; optional: a race at night (also day, eve)
```

Every key is optional and any one is enough: `file` is the model for
everything, and the others fall back to it. A race takes its time of day's
model (`day`, `eve` or `night`), else `race`, else `file`, else another time of
day's, else `menu`. The menus take `menu`, else `file`, else the race's. So a
car with only `file` (or only `menu`, or only `race`) uses that one model
everywhere, and a `menu` + `race` pair covers both. The time of day is the
course's, as for the disc's cars.

The glTF loader is `src/formats/model/gltf.*`. Use glTF's own conventions:
metres, +Y up, the car facing +Z. Put the origin at the wheelbase midpoint on
the ground, like GT3's own car models. The loader handles triangle meshes,
node transforms, normals (computed when missing), one UV set, vertex
colours, base colour factors and embedded PNG textures. JPEG textures, and
textures kept in separate files beside the .glb, are not read: those surfaces
show white (tinted by their base colour); the Mods screen names each one
under its car (`texture "plate": JPEG, shows white (use PNG)`), and so does
the log. In Blender's glTF export, set **Images** to PNG rather than
Automatic, which can pick JPEG. Materials are
recognised by name:

| Name contains | Treated as |
|---|---|
| `paint`, `body` | car paint: takes the chosen paint colour, reflective |
| `glass`, `window` | glass, reflective; alpha blended when its alpha is under 1 |
| `chrome`, `metal` | its base colour, reflective |
| `brake`, `tail` | rear lamps, lit while braking |
| `head`, `lamp`, `light` | lamps, self-lit |
| anything else | lit with its base colour (trim, grille, tyres...) |

Colours are glTF's: base colour factors, vertex colours and emissive factors
are linear, as Blender writes them, and the game shows them as your 3D program
does (a paint picked as `#9B1B24` in Blender shows as `#9B1B24`). PNG textures
are shown as they are.

A material whose alpha mode is **Blend** is drawn see-through; one whose alpha
mode is **Mask** (Blender: "Alpha Clip") is cut out where its texture's alpha
is under the cutoff, for grilles and spokes.

The body is lit with GT3's car lighting and gets GT3's reflection pass on paint
and glass. Wheels, tyres (but for their picture: "The tires' picture"), the ground shadow and camera points still come from
the donor's car file; the shadow is stretched to the car's size. The lamp glows
(the flares round the lamps at night and on the brake lamps) are the donor's
too, unless the car file places them.

#### Baking car textures

Part of the sheen on GT3's paint is already in the body texture. On the
New Beetle, a broad band of light runs along the top of the door and curves
over each wheel arch. The lower door is much darker, with a thin bright line
on the sill. On the V8 Vantage, the band follows the shoulder crease and
picks out the edges of the side vents. These shapes stay on the panels as
the scenery moves across them in the game's reflection pass.

**See it on your disc.** Try these exports with the US GT3 v1.00 disc:

```sh
gt3tool model game.iso cars/day/vw0020 beetle --paint=4 --no-reflection
gt3tool model game.iso cars/day/am0006 vantage --paint=4 --no-reflection
```

Open `beetle/vw0020_tex24.png` and `vantage/am0006_tex19.png`. Both are
512 × 128 side views. Look at how much of the car's shape you can read in
the picture alone. Try the Beetle again with `--paint=2` in another folder
to see how the same contours carry across red and yellow paint.

**Build the sheen into your paint.** Baking means saving shading into a
texture. Make two images. Ambient occlusion (AO) darkens recesses around
door handles and under trim. Soft studio lighting gives the broad panels
their shape. AO alone leaves the middle of the door flat.

1. **Prepare the surface.** Work on a copy. Unwrap the mesh so each face
   has its own space on the texture (UV map). Leave gaps between pieces so
   shading won't bleed across seams. Keep nearby bodywork in place so it
   can shade the panels.
2. **Bake the creases.** In Blender, choose [Cycles](https://docs.blender.org/manual/en/latest/render/cycles/baking.html).
   In the Shader Editor,
   add an Image Texture node, create a blank image and leave the node
   selected and unconnected. Select the mesh and use **Render Properties →
   Bake → Ambient Occlusion**. Save the image. Expect pale open surfaces
   and darker corners.
3. **Bake the soft light.** Put a large white area light above and slightly
   to one side of the car. Give the body a temporary white diffuse material.
   Select a new blank Image Texture node in that material. Bake **Diffuse**
   with **Direct** and **Indirect** enabled and **Color** off. Save this
   second image. Move the light and rebake until the shoulder is lighter
   than the lower door. Check both sides of the car.
4. **Shape the sheen.** In an image editor, start with the studio bake.
   Paint a soft light band along the shoulder, taper it around the arches
   and pick out sharp edges like the sill with a narrower stroke. Check
   that the band lines up where the door meets the wing. Add the AO on a
   Multiply layer and lower its opacity until the gaps still show detail.
5. **Keep the paint tintable.** For a car with `[paints]`, use white for
   the brightest areas and neutral greys for the rest. White lets the
   selected colour show at full strength. Grey darkens it. Restore the
   paint material and connect the finished PNG to **Base Color**. Embed
   it in the GLB using the same UV map. A separate AO map won't show up
   in the car loader.

Check the texture on the model with a flat, unlit preview in Blender. You
should still see the curve of the wings and doors. Then rotate the car in
the game and try a light and a dark paint. If the panels only take shape
when a reflection crosses them, revisit the gradient. If a sharp glint
looks stuck to the door, soften it and let the game add the moving highlight.

**Finish the other surfaces.** Bake the trim, grille, interior, badges and
lamp housings too. For coloured parts, layer the shading over the original
texture with Multiply and adjust the opacity to keep the colours clear.

For headlights and tail lights, use close-up photos of the real car as
references for lens ribs, reflectors and dark dividers. Check the rear lamps
with the brakes off and on so that detail survives both states.

#### Material settings

A car of the game's own sets its lighting and reflection per material: how
much of the light it takes, how bright and tight its highlight is, and how
strongly its reflection pass shows. A glTF body gets those values from each
material's name (the table above) or, in a file the game exported, from the
material's own `gt3r` properties. A `[material.<name>]` section sets them
for every material whose name contains `<name>` (ignoring case; when several
sections match, the longest name wins).

Once the [paint gradient](#baking-car-textures) looks right, try this
community starting point in the car's INI.
It reduces the light on the whole panel and adds a soft highlight. It leaves
the reflection weight alone. If your material is called `body`, change the
section to `[material.body]`.

```ini
[material.paint]       ; matches body_paint
ambient = 0.82
diffuse = 0.82
specular = 0.48
shininess = 8
```

Compare with a disc car on the same track, in both sun and shade. If the
whole panel looks washed out, lower `ambient` in shade or `diffuse` in sun.
If just the bright spot is too strong, lower `specular`. If reflected scenery
hides the paint, try adding `reflection = 0.8` under the same heading and
adjust from there. Remove the section to return to the model's original look.

| Key | What it sets | Without a section |
|---|---|---|
| `ambient` | the base colour's share of the ambient light | 1 |
| `diffuse` | the base colour's share of the lights | 1 |
| `specular` | the highlight's strength | 0 (no highlight) |
| `emission` | a glow of its own | 1 for lamps (brake lamps: while braking), else 0 |
| `shininess` | the highlight's tightness | 0 |
| `reflection` | the reflection pass's weight, 0 to 1; 0 removes the pass | 1 for paint and glass, 0.6 for chrome and metal, else 0 |
| `reflection_c0`, `reflection_c1` | the pass's weight across the surface: c0 + c1 × min(cos, 0) of the angle between the eye and the surface, so a negative `reflection_c1` makes glancing angles reflect more | 1, 0.8 |

Colors take one number or three (red, green, blue). GT3 draws only three
highlight shapes, so `shininess` is a choice of three: under 6, 6 to 12, and
12 or more. The values without a section are what the game's own cars most
often have for each kind of surface (measured over all of the disc's cars and
their paints): paint, glass, chrome and the rest of the body take the whole
ambient and diffuse light with no highlight; painted bodies and windows reflect
at full weight, chrome wheels at 0.6. Many of the disc's paints add a
highlight: solid ones a `specular` of 1 with a `shininess` under 12, metallic
ones a `diffuse` of 0.5, a `specular` of 1.5 to 2 and a `shininess` of 16.

Omitted keys keep the values from the material's name or its `gt3r` properties.
You can also add a reflection to plain trim with `reflection = 0.4` under
`[material.trim]`. On a file that carries its own reflection
passes (the `env_` materials of an exported car), `[material.env]` sets them.

#### Levels of detail (LODs)

Races switch cars between three levels of detail as they shrink on screen (and
use the farthest level in the rear-view mirror and when the frame-rate budget
trims detail on mobile and VR):

- **LOD 0** — close up, the player's car, menus, garage and photo mode.
- **LOD 1** — mid-distance opponents (~12,000–24,000 triangles works well for
  high-detail mod cars).
- **LOD 2** — far opponents and the rear-view mirror (~3,000–6,000 triangles).

To supply your own LODs in a single `.glb`, parent each level's meshes under an
Empty node (or name the mesh node itself) starting with `LOD 0`, `LOD 1` and
`LOD 2` (`LOD0`, `LOD_1`, `lod 2`, etc. are all accepted; unlabelled nodes go to
LOD 0). The lowest number in the file is drawn as LOD 0 and the next two as LOD 1
and LOD 2; any coarser levels are left out. Keep the same material names across levels so paint, glass and lamp
behaviour stay consistent as a car switches distance.

If a `.glb` has only LOD 0 and more than 20,000 triangles, players can opt into
automatic LOD 1 and LOD 2 generation on load via **Settings → Video → Generate
LODs for mod cars** (`[video] generate_mod_lods = on`, off by default; used when
**Car detail in races** is `Original` or `High`). Automatic generation uses a
seam- and material-preserving simplifier while leaving LOD 0 completely
untouched. A body that hardly simplifies (every edge hard, or many small loose
parts) keeps LOD 0 at every distance. Hand-authored `LOD 1` or `LOD 2` nodes are always used when LODs are
active and take precedence over automatic generation.

#### Lamps

```ini
[lamps]
head = 0.62 0.62 2.07, -0.62 0.62 2.07   ; lit with the lights on
tail = 0.62 0.86 -2.08, -0.62 0.86 -2.08 ; lit with the lights on (rear)
; brake: left out, the tail lamps' points
```

Each list is the glow's points, a comma between them: x y z in the body's own
glTF frame (metres, the car facing +Z, the origin on the ground). Blender's
glTF export turns its Z up into +Y, so a point Blender shows at (x, y, z) is
written `x z -y`. The glows move with the body (`lower_mm` too).

- `head` is every lamp lit with the lights on: headlamps, but also markers, fog
  lamps or a racing car's single rear light. `tail` and `brake` are the rear
  lamps lit with the lights on and while braking.
- A list replaces the donor's. One left out keeps the donor's, except `brake`,
  which takes `tail`'s points. Write a list empty (`brake =`) for none.
- Each glow is drawn like the donor's nearest lamp of the same list, turned to
  its side of the car: its colour, beam, size and so on.
- `head_scale`, `tail_scale` and `brake_scale` size a list's glows against the
  course's lamp (1 = normal, 1.5 = half again as big); two numbers make a bar,
  wide and high (`brake_scale = 2.5 0.3` for a strip).

Any lamp can also set its own look after its point, in any order:

```ini
brake = 0.62 0.86 -2.08, -0.62 0.86 -2.08, 0 1.10 -1.90 scale 2.7 0.25 color 1 0 0
```

| Field | Meaning |
|---|---|
| `faces x y z` | the way it shines (glTF frame), 1 long; shorter dims a lamp with a power above 0 |
| `across x y z` | the direction of its width (a bar's long side), 1 long; longer widens a bar |
| `scale a [b]` | as `<list>_scale`, for this lamp |
| `test x y z` | the point tested for being in sight: on the lens, or a little outside it |
| `color r g b` | its own colour, 0 to 1 (the course's lamp colour and brightness multiply it) |
| `power n` | how narrow its beam is, 0 to 32: 0 the same from every side, 16 a headlamp's, 4 a tail lamp's |
| `fade 0` / `fade 1` | a brake lamp lit only while the brake is down (0), or fading in and out with it (1) |
| `flash n phase`, `spoiler 0` / `spoiler 1` | Gran Turismo 4 Revisited: a flashing lamp's pattern (1, 2) and phase in seconds; a lamp on the stock spoiler. Read here and ignored |
| `ring r [n]` | a ring of `n` bars (3 to 32, 12 if left out) of radius `r` metres around the point, square to `faces` (which a ring needs), each bar along the ring: a headlamp's halo ring, a round tail lamp. The lamp's other fields are each bar's (`scale 0.4 0.1` for thin ones); its `test` point moves with each bar. The bars count against the list's 32 lamps |
| `glow 0` / `glow 1` | a `tail` lamp drawn with a glow, as head and brake lamps are, not only the faint halo the original draws for tail lamps: side markers, LED running lights. Give it `faces` and a `power`. Round lamps only (`scale` as wide as high): a bar, as a ring's bars, has its halo only, as head and brake bars do |

For example, a round LED ring around each headlamp and amber side markers lit with the lights:

```ini
head = 0.62 0.62 2.07 faces 0 0 1 ring 0.09 16 scale 0.35 0.08 test 0.62 0.62 2.11 color 1 1 1 power 8, -0.62 0.62 2.07 faces 0 0 1 ring 0.09 16 scale 0.35 0.08 test -0.62 0.62 2.11 color 1 1 1 power 8
tail = 0.62 0.86 -2.08, -0.62 0.86 -2.08, 0.91 0.55 1.70 faces 1 0 0 test 0.94 0.55 1.70 color 1 0.45 0 power 2 glow 1, -0.91 0.55 1.70 faces -1 0 0 test -0.94 0.55 1.70 color 1 0.45 0 power 2 glow 1
brake = 0.62 0.86 -2.08, -0.62 0.86 -2.08   ; written: left out, it would take the markers too
```

`ring` is a shorthand: the bars are lamps of the kind the disc's cars have, so a
ring could be written into an original game's car file too. `glow` is not: the
original games draw a tail lamp's halo only. (There, a side marker can go in
`head`, whose lamps glow, lit with the lights.)

A lamp that sets `faces`, `color` and `power` needs nothing from the donor (its
other fields: as wide as high, scale 1, tested at its point, fading).
`gt3tool car-lamps <label>` prints a disc car's lamps in this form, every field
set, in the frame of a body standing where that car does: a starting point to
move, or to compare against.

```bash
gt3tool car-lamps game.iso r34_gtr_v_99
```

#### The tires' picture

The game builds every car's tires itself, sized from `[tires]`, and paints them
with the donor's tire picture. A car can bring a picture of its own instead
(grooved treads, lettered sidewalls, rally tires), whether it has a body of
its own or the donor's shell:

```ini
[model]
tire = models/tire.png         ; relative to the mod folder
```

To see the layout on the donor's tires, choose **Save textures** on the Mods
screen. Search `texture-dump/<serial>/textures.txt` for `menu/cars/<model>`
(256 x 128 tires) or `cars/day/<model>` (128 x 64). Many cars share the same
picture. The game saves it only once, under the first file that uses it.
Use the key in the first column to find the PNG in the dump.

Save your own picture at the path in `[model] tire`. To try an edit, leave the
Mods screen open while you edit and return to the game. The next time you
load the car it will use the updated picture.

- **Down the picture**, across the tire: the top half is the tread, from its
  inner edge (the top row) to the outer shoulder (the middle row); the next
  eighth is the shoulder; the bottom three eighths are the outer sidewall, from
  the shoulder down to the rim (the bottom row).
- **Across the picture**, round the tire: it repeats as many times round as
  the donor's picture does (twice for most of the disc's cars, once for
  others, many of the race cars among them). The tread runs one way round the left
  tires and the other way round the right ones; the sidewall reads the same
  way on both. Each wheel starts at a different point in the picture.
- It is drawn without mipmaps, as the disc's are (256 x 128 in the menus,
  128 x 64 in races): a picture much larger than that shimmers. At most
  2048 x 2048, PNG only.
- The tire's shape, shine and lighting stay the donor's: a picture brings no
  relief, only its colours.
- Every tire of the car wears it: the menus', the race's at every distance,
  and showroom wheels in races. It takes the place of a texture pack's picture
  for the donor's tire.

Each axle can wear a picture of its own, so the front and rear tires can have
different treads (a 1998 Formula 1 car's three grooves in front and four at
the rear, slicks on one axle, a wet-weather block pattern...):

```ini
[model]
tire_front = models/tire_front.png ; the front tires
tire_rear = models/tire_rear.png   ; the rear tires
```

`tire` still covers both axles; `tire_front` or `tire_rear` takes its place on
that axle only, so a car can give `tire` and one of the two. Each picture
follows the layout above. The tread is painted, not modelled: every tire keeps
the donor's round shape, sized from `[tires]`, whatever its picture shows.

A picture the game cannot draw (missing, not a PNG, too large) leaves the
donor's tires (for `tire_front` or `tire_rear`: that axle on `tire`'s picture
when the car gives one, else on the donor's); the Mods screen says so under the
car, and so does the log. With both `tire_front` and `tire_rear` given, `tire`
covers no axle: the game neither reads nor shares it.

Online, the pictures go with the car to players who download it. A car whose
tire picture the game cannot draw, or which names one file twice in different
capitals (`Tire.png` and `tire.png`, also with a dealer picture or body), keeps
its fallback on your own copy but is not shared: the lobby says which picture
and why, and the other players see a substitute car. Games older than
`tire_front` and `tire_rear` refuse a car that uses either, and their players
also see a substitute car.

## Adding wheels

New rims for the wheel shop, or for a mod car to wear. Each one is a file in
the mod's `wheels/` folder with a model of the rim:

```ini
; mods/my_wheels/wheels/mesh_racer.ini
[wheel]
label = mesh_racer             ; optional: the file name without .ini
brand = BBS                    ; the wheel shop maker it is sold by
model = models/mesh_racer.glb  ; the rim, relative to the mod folder
picture = pictures/mesh_racer.png ; its 52 x 52 tile in the shop and the garage
```

- **The label** names the wheel in saves, replays and `[model] wheel`: up to
  32 lower case letters, digits and `_`. It must not be one of the disc's
  wheels (`gt3r --browse wheel/` lists them); when two mods give the same
  label, the higher priority one's wheel is used.
- **The brand** puts the wheel on that maker's page of the wheel shop: one of
  the disc's makers (Bridgestone, BBS, Dunlop, Falken, Enkei, OZ Racing, RAYS,
  Speedline, Yokohama; "OZ" is enough). Any other name opens a new maker in the
  shop, at the end of its list of makers, with the name written in the menu
  font. Give it a logo for its page (480 x 144 PNG, shown above the list):

  ```ini
  [brand]
  logo = pictures/my_brand.png
  ```

- **For sale:** `for_sale = no` keeps a wheel out of the shop, for a mod car
  that wears it (`[model] wheel = mesh_racer` in the car's file, or
  `wheel_front` / `wheel_rear` for one axle). Such a wheel
  needs no brand.
- **Price:** every wheel costs what the disc's do (500 Cr).

Bought mod wheels go to the garage's wheel list like the disc's, and the car
wears them in the menus, in races and in its replays. When the mod is off or
removed, the cars on its wheels show their own wheels again (a saved car keeps
the label, so turning the mod back on brings the wheel back). In online races
(when the lobby allows mods), players who do not have the wheel are offered it, as
a mod car is: it is checked, then added to their mods. Players who skip it, or
whose game is older, see the car on its own wheels.

### The rim model

The rim is a binary glTF file (`.glb`), read as car bodies are (see "Car
models": PNG textures, materials recognised by name, Blend and Mask alpha).
The game draws it as it draws its own rims: it sizes it to each car's wheels,
puts the tyre around it, turns it and mirrors it for the right side. So model
it as the game's own rims are made:

- **Unit size:** 1 unit is about the rim's radius (the game scales it by the
  tyre's radius less three quarters of its sidewall; its own rims reach about
  1.02 units from the axle).
- **The axle along X**, the centre of the wheel at the origin, the outer face
  of the rim on the plane x = 0 facing +X, the rest of it, the spokes' depth
  and the barrel, from there towards -X (the game's own reach about 0.12 to
  0.18 units deep).

The easy way to get all of this right is to start from one of the disc's
rims: export it, change it, and save it as your own:

```
gt3tool model <iso> wheel/enw001_s out/ --gltf          # the races' rim: out/enw001_s.glb
gt3tool model <iso> menu/wheel/enw001_s out/ --gltf     # the menus' rim, more detailed
```

Each writes `out/enw001_s.glb` (the two overwrite each other: use a folder
for each), which loads as a mod wheel's rim as it is. Its materials are named
for the rim loader: `chrome_...` for the surfaces the disc's rim reflects on,
`mat_...` for the rest (the see-through spokes of a race rim). Import it in
Blender (File > Import > glTF 2.0), change it, and export it as glTF Binary
(`.glb`), Blender's default.

The disc keeps two rims for each wheel: a detailed one for the menus and a
simpler one for races (flat faces with cut-out spokes). A mod wheel can do the
same; every key is optional and any one is enough:

```ini
model = models/rim.glb         ; everywhere
menu = models/rim_menu.glb     ; dealers, garage, wheel shop (and "Showroom wheels in races")
race = models/rim_race.glb     ; races
```

The menus take `menu`, else `model`, else `race`; races take `race`, else
`model`, else `menu`. Name a material `chrome` or `metal` to give it the shine
and reflections of polished rims, and `paint` or `body` for a painted, glossy finish in the colour you give it.
The tyre comes from the car, as with the disc's wheels.

In races a mod rim spins sharp, or close up with "Showroom wheels in races" on,
blurred by turned copies of itself (the disc's race rims blur by turning their
one round picture, which a model's textures are not).

A glTF race rim can have a turning rim of its own, drawn in its place once the
wheel turns fast (from the same speed at which the disc's rims on the other
cars switch to their spinning picture), on every car, yours included (in the
main view; the mirrors show the race rim):

```ini
[wheel]
race = models/rim_race.glb
race_blur = models/rim_race_blur.glb ; relative to the mod folder
```

Make it as the race rim (the same unit size, axle and outer face), with its
spokes smeared round the wheel as a fast-turning rim looks: for example the
race rim with its spokes replaced by a see-through disc of their blurred
colours. A `[shape]` does not reshape it. It is drawn in races only, not close
up with "Showroom wheels in races" on (the turned copies blur that rim), and
not when the race rim is one of the disc's (`disc:`): those turn their own
spinning picture. Gran Turismo 4 Revisited reads the same key. A turning rim
the game cannot read leaves the race rim turning as it is (the log says so).

### Reshaping a rim

A wheel can reshape its rim, its own model's or one of the disc's, with three
settings. A disc rim needs no model at all: `disc:` and its name
(`gt3r --browse wheel/` lists them) take the disc's race and menu rims of that
wheel.

```ini
[wheel]
label = enkei_deep
brand = Enkei
model = disc:enw001_s          ; the disc's own rim
picture = pictures/enkei_deep.png

[shape]
depth = 1.8                    ; 0.25 to 4: the rim's depth (the spokes and barrel) times this
dish = 0.15                    ; -0.5 to 0.5: the middle pushed in (negative: out), easing to nothing at the lip
lip = 2                        ; 0.25 to 4: the lip (the outer 15 % of the rim) this many times as wide
```

- **depth** makes the whole rim deeper (more than 1) or flatter (less than 1).
- **dish** moves the centre in towards the car, so the spokes slope from the lip
  to the hub; a negative dish pushes the centre out.
- **lip** widens the plain outer band of the rim and shrinks the spokes inside
  it to make room (or the other way round, under 1).

The distances are in units of the rim's radius, so a shape looks alike on every
car. The game's race rims are nearly flat discs with the spokes cut out, so
depth and dish show most on the menus' rims and with "Showroom wheels in
races" on. Each setting may be left out (depth 1, dish 0, lip 1: as modelled).

The Mods screen lists each wheel under its mod, with its maker or why it did
not load (a missing model, a label the disc already has, a shape out of
range...).

### Selling a car's stock wheels

Every car comes on rims of its own, which the wheel shop does not sell. On
the **Car database** screen, **Export** → **Export wheels to shop**
(**Select**) puts the chosen car's stock wheels into the wheel shop of that
disc; the button then reads **Remove wheels from shop**. The car's
specifications show whether its stock wheels are at the shop. Cars without
rims of their own (mod cars) have no such button.

The wheels are sold under the car's maker (a car with no maker: under its
name), as a maker of the wheel shop's own (a new page at the end of its list
of makers, the name in the menu font), for
500 Cr like every wheel; their tile is a picture of the rim. Bought,
they go on any car as other wheels do. Cars that share a body share their rim,
so they share one wheel.

It is an ordinary mod wheel, kept in one mod per disc, `mods/wheels_<disc>/`
(`wheels_us`), whose `mod.ini` says `discs = <disc>`: it is on for that disc
only. Each car's rim is a file in its `wheels/` folder, named after the rim
the disc keeps for the car's body model with `_stock` added, the rim being the
disc's own:

```ini
; mods/wheels_us/wheels/au0005_stock.ini
[wheel]
label = au0005_stock
brand = Audi
model = disc:au0005
for_sale = yes
```

The label is not the disc rim's own name: a mod wheel's label cannot be one of
the disc's wheels, and this one tells a bought copy of the rim from a car on its
stock wheels in saves and replays. Taking the last wheel out removes the mod.
The file can be edited like any wheel (a `picture`, a `[shape]`), and the mod
turned off on the Mods screen. Any wheel without a `picture` whose rim is the
disc's (`disc:`) shows a picture of that rim as its tile.

## Adding courses

`courses/<label>.ini` lists a course of your own next to the disc's in custom races, the
Event creator and Online battle.

```ini
[course]
name = My Circuit
surface = tarmac     ; or dirt: the cars get dirt tires
icon = icon.png      ; the small tile on GT Mode's race buttons and in the course picker (55 x 42, or a multiple)
logo = logo.png      ; the course picker's logo (3:1 fills its space)
map = map.png        ; the course picker's map
picture = still.png  ; the picture behind the course picker (4:3)
```

The pictures are PNGs in the mod's folder, each optional. GT Mode's race pages show the name either way.

The course itself is a course file ([formats/course.md](formats/course.md)) at
`files/courses/US/<label>` in the same mod. The game loads it when the mod loads, as a race
would: a course whose file is missing, or whose road, AI lines, driver sets or scenery do not read,
is left out, and the reason is in the mod's errors. A label the disc already has is refused (put a
replacement for a disc course in `files/` alone), and so is one starting `L_` (the license
sections' labels, which the course lists leave out).

In **Online battle**, choose a mod course to offer it to the other players. Anyone missing it
chooses **Download** or **Leave lobby**. The game checks the installed course before the race.
If two different courses share a label, disable the conflicting mod before rejoining.

For a shareable course, use a unique label of up to 44 letters, digits, underscores or hyphens.
Keep your course definition, pictures and custom parts together in one mod. Refer to courses on
the disc by label so each player reads those parts locally. The package includes only this
course's recipe and the inputs it uses from your mod. The host builds course files from any
`.glb` inputs first. The mod car rule has no effect on courses.

The finished package can be up to **128 MiB** for a direct download. Keep it within
**32 MiB** for guests using the relay. Those guests can still race on a larger course
if they install the same mod before joining. The same download limits apply to cars,
wheels and liveries, one package at a time.

### Course recipes

A course's INI file can instead say what its course is made of, and the game builds the course
file when the mod loads: a mod can be the INI alone.

```ini
[course]
name = Trial Mountain (wet)
base = trialmt          ; the course it starts from: a course's label (its file name: trialmt, r_route5)

[parts]                 ; parts of other courses (a label), or of a file in the mod (a path with a . or /)
sky = route5
environment = parts/evening.glb

[conditions]
road = wet              ; or dry
like = route5           ; the road reflection's settings of this course
```

**base** is a course's label, or a file in the mod (a course file, or a course `.glb` from
`gt3tool course-obj ... glb`). Without `base`, the course starts from the mod's own course
file at `files/courses/US/<label>`; a recipe with both is refused (keep one). A recipe that
names only its base gives that course's file byte for byte.

**[parts]** replaces groups of the course's sections ([formats/course.md](formats/course.md)
"Container") with another course's or file's, in the order given; a section the source lacks is
then absent. Each part is the sections that only work together:

| Part | Slots | What it is |
|---|---|---|
| `scenery` | 1–4, 7, 29 | the scenery model, its visibility lists and its lamp glows (both name the model's nodes) |
| `reflection_scenery` | 5, 6 | the scenery the cars' reflections show |
| `road_reflection` | 9, 10, 13, 14, 25 | the wet-road reflection's models (the scenery mirrored below the road, the mask), their visibility lists, slot 25 |
| `sky` | 21, 23, 24 | the sky dome, the small one the cars reflect, the mirror's |
| `backdrop` | 22 | the distant mountains or skyline |
| `smoke` | 26 | the tire smoke and dust pictures |
| `road` | 27, 28, 31, 33, 34, 36 | the road and everything laid out along it: surfaces, walls, checkpoints, start grid, pylons and cones, the AI lines, the course map, the replay cameras, a license test's driving line |
| `billboards` | 30 | tree and spectator sprites |
| `environment` | 32 | fog, lights, sun, lamp colors, color grade, the road reflection's settings |
| `ambience` | 35 | the course's ambient sound sources |
| `driver_params` | 37–40 | the AI drivers' settings |

A part from a `.glb` is made from that file as course-import makes it (its road with the road
layer's surfaces, its models from their layers; a model of your own, made in a 3D program, as
"Building a course's layout in Blender" describes). Parts from courses of different places race,
but look as they are: another course's road under this scenery is that road, and its road
reflection mirrors that course's scenery.

**[conditions]** apply after the parts:

- `road = wet` sets the wet flag of every road triangle; `road = dry` clears it. On a wet
  triangle the road materials that have a wet kind (tarmac, curbs, materials 7 and 9) take its
  grip (the tires' wet surfaces), and the tire smoke and sounds are the wet ones; and the race fits every car with wet tires (the course's category,
  as the wet Route 5's). `surface = dirt` with `road = wet` is refused.
- `like = <course>` takes that course's road reflection settings (its environment's reflection
  pass: blend, blur, fog, mirrored cars and lamp streaks). The reflection itself needs its
  models: a base that has them (the Route 5 and Route 11 families), or the `road_reflection` part.
  The other courses have none, and `like` alone changes nothing you see there.
- The rest of a wet course's look (the overcast sky, the light) is the course's `sky` and
  `environment`: take them from the wet Route 5 as parts.

A recipe that sets neither `surface` nor `road` takes its base course's category (a recipe based
on the wet Route 5 gets wet tires). Errors (an unknown part, a missing course or file) leave the
course out, and are in the mod's errors.

`gt3tool course-recipe <iso> <mod>/courses/<label>.ini <out>` writes the course file a recipe
makes: a course file like the disc's, for `files/courses/US/<label>` (the INI then keeps only
`name` and `surface`, plus `road = wet` under `[conditions]` for the wet tires, and its
`[weather]`, which no course file holds).

### Weather

A course's INI file can ask for weather the disc's courses do not have: falling rain,
lightning with thunder, a darker picture. It is drawn and played over the course; nothing the
cars drive on changes (a wet road's grip and spray are `road = wet` under `[conditions]`).

```ini
[course]
name = Trial Mountain (thunderstorm)
base = trialmt

[parts]
sky = route5            ; the wet Route 5's overcast sky and light
environment = route5

[conditions]
road = wet
like = route5

[weather]
rain = heavy            ; off, light, heavy, or a number from 0 to 1
lightning = on          ; or off
darkness = 0.3          ; 0 to 1: the share of light taken from the picture
```

- **rain**: streaks falling around the camera, slanted as the camera moves through them, and
  the rain's hiss. `light` is 0.35, `heavy` 1. Drawn in every race view and replay, in both
  halves of a two-player race; not in the rear-view mirror or on the wet road's reflection.
- **lightning**: every 8 to 22 seconds (the first 4 to 10 seconds into the run) a flash of one
  to three pulses lights the sky, and the thunder follows 1 to 6 seconds later, the weaker
  flashes' later. The times come from the course's label: every run on the course and its
  replay flash at the same moments.
- **darkness**: the picture darkened by that share; the lamps and the cars' lights glow through
  it. Each flash lifts it for a moment.

The weather lives in the INI only: it is not part of the course file. A recipe makes the
same file with or without `[weather]`, `gt3tool course-recipe` writes no weather, and a mod
whose course is its own file keeps `[weather]` in its INI beside it. The player sets how much
is shown in Settings → Display → Weather effects (Automatic, Full, Reduced, Off). A value
`[weather]` does not know, or a key it does not have, leaves the course out, with the error
in the mod's errors.

### Building a course's layout in Blender

A course `.glb` (`gt3tool course-obj <iso> <course> <outdir> glb`) holds what the race reads of
the course as objects to edit ([formats/gltf.md](formats/gltf.md) "Road" and "Layout"): the
road's triangles (layer `road`, a mesh per segment, a material per surface) and its layout
(layer `layout`). Import it with "Data > Mesh > Attributes" ticked in the glTF importer, so the
points keep their numbers. A course of your own drivable layout, on another course's scenery:

1. **Road.** Model the road as meshes named `segment 0`, `segment 1`, ... (about 30 m of road
   each, in lap order), materials named for their surface (`surface tarmac`, `surface grass`,
   `surface curb`, `surface tarmac pit` ...). Pieces that meet share their edge vertices exactly.
   Delete the course's own road meshes: a road keeping none of its triangles is built as a new
   road.
2. **Walls.** A mesh `wall <n>` per wall: a loop of edges along the road's outer edge (a chain
   is closed for you). The road must be on the wall's left as it runs; new walls are turned that
   way for you.
3. **Start grid.** Empties `grid 1` (the pole) to `grid 6` (or 8), on the road, each facing
   along the lap with its +y axis (Blender's view; glTF's -z).
4. **Checkpoints.** One mesh `checkpoints`: a line (two vertices, one edge) across the whole
   drivable width every 10–20 m round the lap. They are put in lap order for you, starting at
   the line nearest the pole ahead of it (the start line), and their track distances measured.
   On a course you edit, new lines go between the ones beside them.
5. **AI line.** A mesh `ai line 5` (the main racing line; `ai line 0` to `2` are the passing
   and pit lane lines, which fall back to it when missing): its points in lap order joined by
   edges, a few metres off the start line (a point on the line itself stops the CPU cars). A
   point's `_GT3R_AI_RADIUS` attribute makes the stretch from it an arc of that radius (metres,
   > 0 turning left); without it the stretch is straight. Headings and road segments are worked
   out for you.
6. **Scenery.** The road layer is what the cars drive on; what you see is the `scenery` layer.
   Model it as meshes of your own under a new empty named `scenery` (the road's surface where
   the road is, walls, the ground around), with pictures of your own, material colors or vertex colors (below); delete
   the exported `scenery` layer (its root empty and all under it; a second object named `scenery.001` is found
   too). Objects may be moved, turned and scaled: they are drawn where they stand. Materials with Backface Culling off (Blender's default) show
   both faces. Keep the
   drawn road on the road layer's faces (copy those faces into the scenery), or the cars float
   above it or sink into it.
7. **The rest from a recipe.** Export the file as `.glb` (with the settings of "Exporting models" above,
   **Loose Edges** among them: the walls, checkpoints and AI lines are edges) into your mod and name it as the
   `road` and `scenery` parts of a recipe; the sky, backdrop, light and sounds come from a
   disc course:

   ```ini
   [course]
   name = My Ring
   base = trialmt
   [parts]
   road = ring.glb
   scenery = ring.glb
   ```

A scenery of your own is drawn whole: the base course's visibility lists (which name its own
scenery's pieces) and its lamp glows are left out with it. Its draw settings come from the
scenery it replaces, so it is read through a recipe. Without a
`scenery` part, the base's scenery stays and the race draws its road, not yours. The sector
split points move with your lap's length (each at the same share of the lap); the course map,
the replay cameras and the AI drivers' settings stay the base's ([formats/course.md](formats/course.md)
"Layout rules"). The cars' reflections still show the base's reflection scenery.

**Textures of your own scenery.** A material's Base Color can be a picture (an Image Texture
node), tinted by the vertex color. It is drawn as painted, without lights or shadows: paint the
shading into the picture or the vertex colors.

- **Tiling** a small picture over a big face: UVs past the picture's edge repeat it, or a Mapping
  node before the Image Texture scales, moves and turns it. Extension "Extend" stops it repeating.
- **Holes** (trees, fences): a picture with transparency whose alpha goes through a Math node
  "Greater Than" 0.5 into the material's Alpha. They are cut out cleanly, whatever is behind.
- **See-through** (glass): the picture's alpha straight into Alpha. These faces are drawn after
  everything solid.
- **Sizes**: width and height that are powers of two (256, 512, 1024) are kept as they are; others
  are scaled down to one, and 1024 is the most a side. Each picture is stored in the game's own
  format with up to 256 colors. A picture may be used by any number of materials.
- **PNG only**: in the export settings set Material > Images to **PNG**. "Automatic" keeps a JPEG
  as a JPEG, and the recipe then says which picture it was.

Faces copied from the exported scenery keep their pictures and brightness, but stand still: flags,
crowds and signal lights do not move or change. Reflections and the road's sheen are not drawn on a
scenery of your own.

## Adding events

GT Mode events of your own: one or more races, each on a course of the disc with
its laps and its opponents, entered as single races or run as a championship,
with entry rules, prize money and a prize car.

### The Event creator

**Event creator** on the main menu makes them without writing a file:

- **New event**, then its **title** and **description**, a **picture** (any PNG;
  it is cropped and scaled to 640 x 448 and fills the screen behind the event),
  an **icon** (any PNG; cropped to the league page's 51 x 27 strip buttons, the
  picture squeezed into them when there is none), the **league** GT Mode lists it in, single races or a **championship**, the
  license it needs, the **car rules**, the **prizes** (per place, the champion's
  bonus, a prize car in a color of your choice or a random one) and the **opponents**.
- In the car picker, open **Filter / Sort** (Square) and choose **Country → Japan**
  and **Drive → 4WD**. Choose **Show results** to browse matching models across
  all makers. You can also filter by engine layout and aspiration, or sort by
  power, weight or year. The figures are for stock cars. Country comes from the
  maker's GT Mode dealer when available. The picker remembers your choices
  while you edit, and the event's entry rules stay unchanged.
- **Car rules** are GT3's own: the car type (race and rally cars, tuned cars,
  stock road cars), the drivetrain, the engine (NA or turbo), the **tires**
  (any, or dirt: only a car with dirt tires enters) and the cars
  allowed. The cars allowed are a list, as the disc's one-make and era series
  have: add cars one at a time, or set the online lobby's filters (class C, B,
  A, S or rally, a power limit, mod cars or not) and **Generate list** from the
  cars that pass as the dealers sell them. The page lists the disc's cars that
  may enter.
- Each **race** has its course, its length (**laps**, a **time limit**, or point
  to point) and **skill**: how its opponents drive,
  the league's own races' driving or the arcade's Easy, Normal, Hard or
  Professional. As in GT3, one skill drives the whole field of a race. A race
  draws its opponents from a pool of up to 32 cars, as GT3's races do: as many
  as it sets (none, to race alone, or up to 31, as the course's start grid has room), in the draw's
  order, so a bigger pool gives a different field each time; you start behind
  them. It can draw more cars than the pool has: once every car was drawn, the
  rest are picked from the pool at random, so a pool of one car makes a
  one-make race. A race uses the event's opponents (every round of a championship does)
  or, in single races, cars of its own.
- Each car of a pool is **stock**, a **version from the disc** (a tuned car as
  one of the disc's races fields it: "As in Sunday Cup"), or **your tune**:
  the parts the tune shops sell for that car, category by category. It has a
  colour of its own, or one drawn at the start. The page shows its power and
  weight as built.
- Every change is saved as you make it, in `mods/my_events/` (`events/<name>.ini`,
  `pictures/<name>.png`, `pictures/<name>_icon.png`): GT Mode lists the event the next time you go there.
  The pages that edit part of an event (a race, its cars, a car, the prizes,
  the car rules) have **Save** and **Cancel**: Cancel puts back what the page
  held when it opened.
  The title, the description and the prize amounts are text fields: a click or
  a tap types in place (a phone's own keyboard); chosen with a controller, or in
  VR, they open the game's keyboard, a number keypad for the amounts (Square
  deletes, Start finishes).
  **Export .zip** saves the event as a mod of its own; another player installs it
  with the Mods screen's **Install from .zip**.

The choices come off the disc that is open: its courses, its cars (mod cars
too) and the leagues of its GT Mode race map. Prizes are capped at what that
disc's own races pay.

### In GT Mode

An event shows on its league's page like the disc's series: its icon in the
strip, its picture full screen, its title and the results so far. Behind it are its race
page and entry page, copied from a disc series with room for its races, with the
course logos, race information, preview and results of the disc's own. You enter
with your active car, which must meet the license and car rules, checked as
GT3 checks its own events.

An event whose league the open disc doesn't have (or that names none) goes to
**Custom Events**, a league added under the disc's own on the race map.

Results are kept in the save. Prize money is paid like a disc race's. Prize
cars work like the disc's: one prize car is given once, for winning the
championship, or for winning every race of single races. Two to four go to the
roulette, which picks one on every win of a championship or of a one-race event,
as the disc's championships and endurance races do. Single races of more than
one race give one prize car. Your events never count for a league, the endings
or the game's completion.

### The file

`mods/<id>/events/<name>.ini`:

```ini
[event]
title = Hot Hatch Cup
description = Three rounds for front-wheel-drive hatchbacks.
title.SP = Copa Hot Hatch                ; optional: the title in one language of the menus (see below)
description.SP = Tres carreras para compactos de tracción delantera.
picture = pictures/hot_hatch_cup.png   ; relative to the mod folder; 640x448 shown
icon = pictures/hot_hatch_cup_icon.png ; the strip button, 51x27 shown (default: the picture)
league = r/beginner/beginner           ; the league page on the race map (see below)
championship = yes                     ; no: single races
prizes = 5000, 3000, 2000, 1000, 500, 250 ; credits for 1st .. 6th
bonus = 10000                          ; the champion's bonus
prize_cars = r34_gtr_v_99:3, vitz_euro_00 ; optional: up to 4 car labels, each :paint id (none: a random paint)
points = 10, 6, 4, 3, 2, 1, 1, 1       ; optional, championships: points by place (default: GT3's 10, 6, 4, 3, 2, 1)
base = Galtezza_e_0501                 ; optional: a disc race whose rules fill the rest

[entry]
license = b            ; none, b, a, ib, ia, s, r
drivetrain = ff        ; any, ff, fr, 4wd, mr, rr
aspiration = any       ; any, na, turbo
cars = any             ; any, race, tuned, stock
allowed = vitz_euro_00, demio_glx_00   ; optional: only these cars may enter
tires = dirt           ; optional: any, dirt (only cars with dirt tires enter)

[field]               ; the pool of every race without its own, and of a championship
opponents = vitz_euro_00:30, sun_e_demio_glx_00, tune:hot_mira:206   ; car:colour id (none: drawn at the start)

[tune:hot_mira]       ; a tuned car: tune-shop items, the rest the car's own
car = mira_tr_xx_avar_97
parts = sus_semi_racing, nat_2, wtr_1, tir_soft

[race1]
course = trialmt
laps = 2
skill = league         ; league, easy, normal, hard, professional
cars = 3               ; opponents it draws, 0 to 31 (0: you race alone), repeating the pool's cars when it has fewer (default: as many as the pool has, at most 5)
start = rolling        ; league, standing, rolling (default: league, the base race's)
tire_wear = on         ; league, off, on (default: league, the base race's)
tire_wear_scale = 2x   ; default, 1x, 2x, 4x: wear on, that many times as fast (default: the race's own)
catch_up = off         ; league, off, on (default: league, the base race's)
grid = listed          ; drawn, listed (default: drawn, as GT3)
place = 1              ; your place on the grid, 1 = pole, or last (default: last, as GT3)

[race4]
course = rome
time_limit = 120       ; minutes, up to 1440 (GT3 cuts it to 255, with a warning): the race runs until the time is over; its laps are not used

[race3]
course = smallova
section = true         ; a point-to-point race in place of laps (default: false)
section_start = 0.25   ; where it starts, a fraction of the lap from the start line (0 to 1)
section_finish = 0.8   ; where it finishes; below the start, the race runs over the start line

[race2]
course = midfield
laps = 3
skill = hard
opponents = r34_gtr_v_99   ; a lineup of its own (single races only)
```

- `title.<code>` and `description.<code>` are the title and description in one
  language of the menus: `JP`, `US`, `GB` (or `BR`), `FR`, `DE` (or `GR`), `IT`,
  `ES` (or `SP`), `PT`, `KR`, `CN` or `TW`, in any case. The menus show their
  translation when available. US and British English can fall back to each
  other. A missing translation uses `title` or `description`. Save the file as
  UTF-8. GT Mode can only show characters supported by the disc's fonts.
  The Mods screen warns about unknown language codes.
- Gran Turismo 4 Revisited reads the same keys and uses `level` (`easy`,
  `normal`, `hard`) for rally tickets. GT3 keeps the key without displaying
  a difficulty label. The Event creator edits `title` and `description` and
  preserves the translations and difficulty when it saves.
- An event's race codes come from its mod's and file's names (`X<mod>_<file>`,
  letters and digits kept, the rest `_`), and its results in the save go by
  them: renaming the file starts the event afresh. Two files whose codes come
  out the same (`cup-1.ini` and `cup_1.ini` in one mod) are not both loaded: the
  first keeps its codes, and the Mods screen gives the other's reason.
- Up to 10 races, `[race1]` to `[race10]`, and up to 31 opponents per race (32
  cars with yours; a pool holds up to 32 cars). The original's races have 6 cars;
  a bigger field lines up behind the course's own grid, two by two along its
  racing line. Places past 6th win no prize money, and no championship points
  unless the event's `points` give them some.
- A pool entry is a car label (`gt3tool car`, or the creator's car page; mod
  cars work too), a car variant of the disc (an opponent as its races field it,
  the labels in their pools), or `tune:<name>`. A colour is a `carcolor.db` id,
  as GT3's records keep each entry's paint (the creator writes them); without
  one the race start draws the paint.
- A tune's `parts` are tune-shop items by their menu names (`sus_sports`,
  `sus_semi_racing`, `sus_racing`, `nat_1`..`nat_3`, `tbk_1`..`tbk_4`,
  `wtr_1`..`wtr_3`, `tir_sports`..`tir_super_soft`, `muf_*`, `clt_*`, `fly_*`,
  `tms_*`, `lsd_*`, `icl_*`, `bkt_racing`, `cpu_on`...); a part the car has no
  record for is left out. The tune becomes a car variant (table 31) with the
  settings the car gets with those parts, as the disc's opponents are.
- Everything a race keeps is a field of GT3's own event record (table 32) or its
  regulation (table 33): a pool becomes the race's entry pool with its colours,
  `cars` its car count, a tune a car variant record,
  `allowed` a regulation (as many cars as a disc regulation holds). GT Mode runs
  the races as it runs the disc's: the same opponent draw, entry check, race
  information, prize pages, results and championship points. A race's `skill` copies the driving percentages of the
  arcade race of that difficulty (Easy `AEST0001` .. Professional `APST0001`, on
  dirt `A?AD0001`) into the race; `league` keeps the base race's.
- `section` makes a race point to point: the grid lines up two by two along
  the racing line behind `section_start`, the clock runs from the green light,
  and each car finishes when it reaches `section_finish`, once (its `laps` are
  not used; the race shows as 1 lap). The start line it may cross on the way
  counts no lap. Points are fractions of the lap from the start line, and the
  creator shows them in km and on the course's map (a tap there places
  them). The race's mini-map marks the start (green) and finish (chequered). Single races of GT Mode and the arcade only; a
  start and finish at the same point race laps. A course without a racing
  line starts on its own grid.
- `time_limit` is the record's time limit (+0x1E4, minutes), as the disc's two
  2-hour endurance races have: the race has no laps, runs until the time is
  over, and each car finishes at its next crossing of the line.
  GT3's records hold up to 255 minutes; a longer time is cut to 255. A
  point-to-point race runs once and takes no time limit.
- `tires = dirt` is the record's dirt-tire rule (+0x1D2), on any course: GT3's
  entry check refuses a car without dirt tires, and its tires can't be changed
  on the race's setting page. Races
  on dirt courses ask for dirt tires anyway, as the disc's rally races do;
  `tires = any` doesn't lift that in GT3 (the file keeps `any`, which other
  games may read differently from no `tires` key).
- The keys other games' records hold and GT3's don't: `tires = standard`,
  `sports` or `snow`, `years` (`1970-1979`, `-1979`, `1990-`), `min_power` (PS),
  `max_weight` (kg), `max_length` (mm) and `country` (`japan`, `usa`, `uk`,
  `italy`, `france`, `germany`, `europe`). The file keeps them, so an event
  made for such a game still loads, but GT3 runs the race without them; GT3's
  entry check has no such rule (gt_mode §8.3). The Mods screen lists each of
  the mod's events with its races, or why it isn't in the game, and under it
  what of its file GT3 leaves out or changes ("[entry] min_power: this game has
  no power limit").
- `start` and `tire_wear` copy the disc's own races' bytes: `rolling` an
  endurance race's start (the field sets off at 80 km/h and you take the wheel
  after 5 seconds), `standing` a series race's; `on` an endurance race's tire
  wear (GT3 has one wear curve), `off` a race without wear. Races on dirt never
  wear their tires, as in GT3.
- `tire_wear_scale` turns tire wear on and makes the tires wear 1, 2 or 4
  times as fast, as **Expert mode → Tire wear** does; a race that has no wear
  of its own takes an endurance race's. The player's own Tire wear choice, when
  not Default, comes first. `fuel_usage_scale` is GT4's (GT3 has no fuel use)
  and has no effect here.
- `catch_up` is the race's rubber band (cars far ahead of you slow down, cars
  far behind you speed up): `off` clears it, `on` copies the arcade Normal
  race's (`ANST0001`, on dirt `ANAD0001`, as Quick race's custom race with
  catch-up on), `league` keeps the base race's.
- [Offline event rules](EVENT_RULES.md) add optional pit requirements, driver changes, time penalties,
  ballast and driver settings for specific parts of a lap. The settings belong to the selected event.
- `grid` and `place` are ours, as `points` is: GT3's records have no field for
  them. GT3 draws a race's opponents from its pool at random, lines them up by
  weight per power (the best on pole) and starts you last. `grid = listed`
  takes the pool's cars in its order instead, from pole (its cars again from the
  top when it races more than the pool has); `place` puts you anywhere on the
  grid. A championship draws its field once, for round 1, so a listed grid's
  order is round 1's pool order.
- `prize_cars` is a prize set as the disc's: a car listed twice comes up twice
  as often in the roulette. An older file's `prize_car` and `prize_paint` still
  read as one prize car.
- `points` is the one value GT3's records can't hold: the original's points
  table is part of its program. It is ours, for fields bigger than GT3's six
  cars; places past the list score none.
- Credits are written as a US or European disc counts them; a Japanese disc pays
  them 100 times larger, like its own prizes. They are stored in hundreds.
- League pages are the disc's own names: `r/beginner/beginner`, `r/amateur/amateur`,
  `r/pro/pro`, `r/dirt/dirt`, `r/end/endurance` on the GT3 discs.
- Each race is a copy of a disc race (`base`, or a GT Mode race of the disc)
  with the file's values over it: with `league`, its start, tire wear, catch-up
  and its opponents' driving come from that race. A course with a dirt surface needs dirt tyres.
- A course or a car the open disc lacks: a car is left out of its lineup; an
  event whose course is missing, or with no opponents left, isn't listed.
- The race codes are `X<mod>_<name>_0001`... (a championship `..._0500`, its rounds
  `..._0501`...), so two mods can't clash. Renaming the file or the mod folder
  starts its results over.

## Paint colours

A mod can give any car new paint colours. A colour is a name, an RGB value and
the finish of one of the car's own paints: no pictures at all. The game makes
the car's paint textures in the new colour from the car's own paints when the
car loads, so panel lines, shading and highlights stay as the disc draws them.

```
mods/
  my_colours/
    liveries/
      sunday_blue.ini
      r34_orange.ini
```

```ini
[livery]
name = Sunday Blue      ; shown in the paint lists (none: the colour's #RRGGBB)
author = you
model = am0006          ; the body it is for: every car on that body gets it
color = #1E3A8A
finish = 4              ; optional: the car's paint (0 = its first) whose finish it takes
```

- **model** is the car's model, the name of its body file `cars/day/<model>`.
  The **Car viewer** (Developer tools) lists every model with the name of a
  car on it (`ni0137  SKYLINE GT-R Vspec`). Several cars share a body (a car
  and its race versions); they all get the colour.
- For a car added by a mod, **model** is `mod:` and the car's label
  (`model = mod:my_car`): its colours follow its own `[paints]`, and **finish**
  is one of those (0 = the first). On a glTF body the colour is simply its paint
  materials' colour.
- **color** reads like the colours of the disc's own paint chips: the car's
  paints show on the body somewhat darker than their chips, and so does a new
  colour, by the same amount for that car.
- **finish** picks the material (gloss, metallic) and reflectivity of one of
  the car's paints. Without it the paint nearest in colour gives its finish.
- The colours follow the disc's paints in every list of a car's paints: Quick
  race (your car and the opponents), the arcade car select, the online car page.
  GT Mode's dealers keep the disc's paints.
- Online, a car in a custom colour sends its colour along, so other players see
  it without the file. Players on an older version see the finish paint.
- Replays keep the colours, even after the file is removed.
- A car whose paints are whole liveries (race cars with sponsors and stripes)
  recolours less well: its paints differ in more than their colour.

- **Sharing one**: the file holds no game data, so a zip with just
  `liveries/<name>.ini` (no `mod.ini` needed) is the whole mod; **Install from
  .zip** takes it. The colour goes on the player's own disc car.
- **With a texture pack**: the pack still replaces the car's textures in the
  disc's paints. In a custom colour the car shows its disc textures recoloured:
  the pack's pictures are keyed on the disc's paints and don't match them.

`gt3tool model <iso> cars/day/<model> <outdir> --color=#1E3A8A[,finish]` exports
the car in a colour (OBJ and PNGs) to try one out. A file the game refuses (no
model, a bad colour, a finish the car doesn't have, a model not on the disc)
is skipped, and the log says why.

## Liveries

A livery is pictures painted over a car's paint: stripes, numbers, logos, or a
whole new design. It goes on the player's own disc car, or on a car added by a
mod (see "On mod cars"), picked like a paint, and holds only what its author
painted.

1. **Make a template** from your disc: **New livery** on the Mods screen
   (choose the car and the paint to paint over). It writes a livery folder into
   the mod `my_liveries` (`liveries/<car>/`) and offers to open it. Or with the
   tool: `gt3tool livery-template <iso> <model> my_livery --paint=0 --scale=4`.
   The folder holds:
   - `body-set0-13-<key>.png`: the car's textures in that paint, enlarged 4×,
     one picture per texture. `body-` pictures are the ones the paint colours
     (on a car of one paint, all of them); `part-` ones are the rest (lamps,
     badges, glass).
   - `guides/`: the same pictures with the car's triangles drawn on them,
     filled by the side they face (blue left, orange right, green top, grey
     bottom, red front, purple rear). GT3 packs each texture with pieces from
     all over the car.
   - `livery.ini` to fill in.
2. **Paint** in any editor, at the template's size or larger (a multiple of
   it), on a layer over the picture or straight onto it. Leave the file names
   alone: they say which texture each picture covers. Open the Mods screen
   again (or restart) to see your changes on the car.
3. **Share** it by playing online (see below), or zip `liveries/<name>/` for
   **Install from .zip**. A zip carries the pictures as they are: delete the
   ones you didn't paint first, since they are the disc's own textures.

```ini
[livery]
name = Sunday Cup #12
author = you
model = ni0137
paint = 0              ; the paint the template was made in: keep it
; color = #1E3A8A      ; optional: a colour of your own under the pictures
```

- **What covers the car**: a picture's transparent parts show the paint, and
  so do the parts that still match the template. You can paint straight onto
  the template and only what you changed goes on the car. The car keeps its
  own reflections and cut-outs (wheel arches, grilles).
- **One texture, two sides**: many cars use one picture for both sides,
  mirrored (the guide shows both sides' triangles on top of each other). Text
  painted there reads backwards on one side.
- **Where it shows**: everywhere the car is drawn. The race car, its evening
  and night versions and the showroom model take the pictures directly (they
  share the textures); the simpler models the race draws at a distance get the
  livery carried over from the detailed body, so you paint it once.
- **Texture packs**: a livery goes over the pack's picture where there is one.
- **Online**: other players get your livery when you race them. Only what you
  painted is sent (the parts that still show the template are left out), each
  player's game checks it against its own disc, and it is kept in their mod
  `downloaded_liveries`. Settings → General → **Other players' liveries**:
  Download, Ask (the default: a prompt for each one), or Off (their cars show the livery's paint).
- **Replays** keep the livery while it's installed.

### On mod cars

A mod car can have any number of liveries: one car, one model, and a livery per
team, each picked from the car's paint list after its `[paints]`. They can ship in
the car's own mod (`mods/my_car/liveries/<name>/`) or in another one, and new ones
can be added later without touching the car.

```ini
[livery]
name = Team Blue #7
author = you
model = mod:my_car     ; mod: and the car's label
paint = 0              ; one of the car's [paints] (0 = the first): what shows where nothing is painted
```

The template comes from the car's own model: choose the car in **New livery**, or

```bash
gt3tool livery-template game.iso mod:my_car my_livery --mods=mods
```

- A **glTF body**'s pictures are named `body-<texture>-<key>.png`: one per embedded
  PNG the model draws with texture coordinates, at its own size (small ones are
  enlarged), `body-` for the textures paint materials use. Paint materials without a
  texture get a blank 1024x1024 picture when their texture coordinates are a layout.
  The menu, race, evening and night models are all covered: a texture they share is
  painted once.
- A picture shows as it is painted: the paint colour tints only what the livery
  leaves unpainted. For a complete design (a car converted with several team
  textures), save each team's texture under the template's file name, at any size up
  to 4096x4096.
- The key is the embedded picture's, whatever the paint. A new version of the car
  whose texture changed needs new templates; changing `[paints]` or the geometry
  doesn't.
- A car on a **shell borrowed from the disc** (no `[model]`) takes liveries the way
  disc cars do, on `mod:<label>` and on that car only; the donor's own liveries stay
  on the donor.
- **Online**, the livery follows the car: a player without the car is offered the
  car first, then the livery. Games before this version show the car in the
  livery's `paint`.

## Menu music

The menu tunes aren't recordings: the game plays them from notes
(`music/music.seq` with the instruments in `music/music.ins`). A mod can put a
recording in place of any of them: a `.wav`, `.flac`, `.ogg` (Vorbis) or `.mp3` file in
`files/music/`, named after the tune.

```
mods/
  my_menu_music/
    files/
      music/
        main-01.flac               <- the title menu
        dealer-01.wav              <- the dealers
```

The names are the tunes' titles in the **Jukebox** (`main-01`, `tune-01`,
`lisence`, `dealer-01`, `wash-01`, `option`, `menu-03b`, `mapmenu`, `home2`);
the ids the game asks for (`gtmenu01`, `dealer01`...) work too. Capitals don't
matter. The Jukebox marks a tune with a recording `MOD`.

A recording loops like the tune it replaces. Without loop points the whole file
starts over at its end. To play an intro once and then loop the rest, give the
file loop points (in samples, counted from the start):

- **WAV**: a `smpl` chunk (the first loop is used), as audio editors and sample
  tools write it.
- **FLAC** and **Ogg**: the tags `LOOPSTART` and `LOOPLENGTH` (or `LOOPEND`, the first sample
  after the loop).

MP3 files always loop whole; their encoder padding leaves a short gap at the
loop, so use WAV, FLAC or Ogg for a seamless one. The recording plays at the menu
music's level and follows the Music volume; it isn't evened out, so match the
loudness of the tunes around it. A file that doesn't decode leaves the original
tune playing (the log says why).

## What can be modded today

| Kind | Status |
|---|---|
| Music (`.ads`) | Works now: replace tracks; the jukebox and the game pick them up. Titles, artists and the song markers that time the replays' Video-mode cuts still come from `bgm/ads.inf` (music §8); the Options music list previews the intro file `bgm/i_<file>` |
| Menu music | Works now: a WAV, FLAC, Ogg or MP3 recording in place of any sequenced menu tune, with its own loop points (see "Menu music") |
| Textures | Works now: PNG texture packs at any size (see "Texture packs"), PCSX2 packs converted; whole `.img` files through `files/` too |
| New cars (`cars/*.ini`) | Works now: data-only cars on a disc car's shell or their own glTF body, including electric ones, sold at GT Mode dealers, new makers included (see above) |
| Cars from your other discs | Works now: any disc car, Gran Turismo Concept's included, exported whole as a mod (see "Exporting cars") |
| Paint colours (`liveries/*.ini`) | Works now: new colours for any car, computed from its own paints, shown online and kept in replays (see "Paint colours") |
| Liveries (`liveries/<name>/`) | Works now: pictures painted over a disc or mod car on a template of it (New livery on the Mods screen), any size, shown at every distance and sent to the players you race online (see "Liveries") |
| Wheels (`wheels/*.ini`) | Works now: new rims as glTF models or the disc's rims reshaped (depth, dish, lip), sold at the wheel shop by its makers or new ones, worn by mod cars and shared online (see "Adding wheels") |
| GT Mode events (`events/*.ini`) | Works now: your own series and championships on the disc's courses, with entry rules, prizes, prize cars (with the roulette), starts, time limits, tire wear and points, listed on a league page; made with the Event creator or by hand (see "Adding events") |
| Course edits | Works now: a course exported to `.glb`, edited and turned back into a course file of the game's own format with `gt3tool course-import`, warning where it passes the PS2's limits, its larger pictures as a texture pack (see "Exporting models") |
| New courses (`courses/*.ini`) | Works now: a course file of your own listed next to the disc's courses (see "Adding courses") |
| Shader mods (`shaders/*.glsl`) | Works now: GLSL post-process passes over the 3D picture, with parameters, on every platform (see "Shader mods") |
| Any other file | Overrides are loaded wherever the game reads the file (menus, models, courses, sounds, databases, movies) |

## Planned

- **Data patches**: small text files that change individual database
  records (e.g. one car's power or price) instead of replacing whole
  databases, so several mods can combine.
- **Scripting** (Lua) for rule sets.

## Rules

Mods should only contain your own work. Don't distribute files extracted
from the game (an exported car, a texture dump).
