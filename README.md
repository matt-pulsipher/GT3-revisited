# GT3 Revisited

An open-source reimplementation of the *Gran Turismo 3 A-Spec* engine for
modern platforms: **Windows, macOS, Linux, Android, iOS, Meta Quest and PC VR**.

[Download the latest release](../../releases/latest) ·
[Installing](#installing) · [FAQ](#faq) · [Modding](docs/MODDING.md) · [Publish your mod](docs/MODDING.md#publish-your-mod) ·
[Controllers](docs/INPUT.md)

[Discord announcements](https://discord.gg/BaxPA5DRA7)

**Project and support** · This is the official GT3 Revisited repository, maintained by
[Matthew Pulsipher](https://github.com/matt-pulsipher) with help from contributors.
Revisited is free. I don’t accept donations. Fundraisers for third-party builds are independent of Revisited.

I maintain this project in my spare time. Reports help me decide what to work on.
I may fix a problem without replying, and I can’t promise a response or a timeline.
I don’t provide individual technical support. Please search [existing issues](https://github.com/matt-pulsipher/GT3-revisited/issues?q=is%3Aissue) before filing.

- [Report a bug](https://github.com/matt-pulsipher/GT3-revisited/issues/new?template=bug_report.yml) in an official build. Attach `gt3r.log` from
  **Settings → Disc & saves → Open log folder**. After restarting, include `gt3r.prev.log` for the previous session.
  If your build offers **Export diagnostics**, you can attach the reviewed ZIP instead.
- [Propose a change](https://github.com/matt-pulsipher/GT3-revisited/issues/new?template=feature_request.yml) for one specific problem. Explain who it affects
  and what you’ve tried. A proposal doesn’t commit the project to implementing it.
- [Community server feedback](https://github.com/matt-pulsipher/GT3-revisited/issues/new?template=community_server.yml) is for setup, configuration and gaps in the
  [server guide](https://github.com/matt-pulsipher/GT3-revisited/blob/master/tools/gt3r-relay/README.md). Send player reports and membership requests to the server operator.

[Pull requests](https://github.com/matt-pulsipher/GT3-revisited/pulls) are welcome. Thanks to everyone who has tested the game,
reported bugs or contributed fixes. You can follow [releases](https://github.com/matt-pulsipher/GT3-revisited/releases) for updates.

**Mods on GameBanana** · [GT3 Revisited](https://gamebanana.com/games/26834) ·
[GT4 Revisited](https://gamebanana.com/games/26837) · [TT Revisited](https://gamebanana.com/games/26838)

**Made a mod?** [Package it for GT3 Revisited](docs/MODDING.md#publish-your-mod) and
[upload it to GameBanana](https://gamebanana.com/mods/add?gameid=26834) so players can find it in **Browse Mods**.

You need a disc image (`.iso` or `.chd`) of your own copy of the game. Nothing
from the game is included here. Cars, courses, menus, movies and music are
loaded from your image at runtime and never extracted to disk.

## What is this?

A native C++ port of GT3. Each part of the game was ported or rewritten to run
on modern hardware:

- **Physics, AI and race rules** are ported from GT3 routine by routine, in
  the same order of operations, with the PS2's single-precision float rounding
  reproduced in software. They're checked step by step against the original,
  with identical results on x86-64 and ARM.
- **Rendering** is a native renderer on Vulkan and Metal through SDL_GPU, with
  OpenGL ES for GPUs without Vulkan. GT3's models, courses, lighting,
  reflections and effects are drawn at your resolution and aspect ratio, not
  upscaled from 640×448. Physics ticks at GT3's 60 Hz, and frames between
  ticks are interpolated for higher refresh rates.
- **Menus, GT Mode, the HUD, cameras, replays and sound** are rewritten to
  match the original, using the disc's own layouts, text, fonts and audio.

Open your disc image to start at the opening movie and title screen, as on a
PS2.

## Features

- The full game: GT Mode, Arcade, licenses, championships, endurance races
  with pit stops, 2-player split screen, the Replay Theater
- Find, install and update mods with the [built-in GameBanana browser](docs/MODDING.md#gamebanana-mods)
  and [adjust their settings](docs/MODDING.md#installed-mod-settings) in the game
- Earn [RetroAchievements in Casual Mode](#retroachievements) and track your progress
  on US, European and Japanese GT3 discs
- Any resolution, widescreen, high refresh rates and MSAA, or the original
  640×448 if you prefer it
- Online races for up to 16 players on PC, Mac, Linux, Android and Quest, with
  a session code and no port forwarding. The host can fill the grid with CPU
  cars up to 32 in all and set car rules, and everyone picks tires and tunes
  their car in the lobby. Players can download mod cars and the host's
  selected mod course right there.
- VR on the Meta Quest (standalone, no PC) and PC VR headsets: stereo 3D with
  head tracking, the HUD in front of you, and the menus on a big screen
- Phones and tablets: touch controls you can move and resize, tilt steering,
  or a controller
- Wheels with force feedback, DualSense adaptive triggers, Xbox impulse
  triggers, and every control remappable
- Quick race: any event with any car, nothing to unlock. For races, choose
  **Standing** from the grid, **Rolling** with a five-second run-up, or
  **Default** for the event's original start. In a custom race you
  pick the track, the laps, up to 31 opponents with their cars, colors and
  skill, and your grid slot. Any car can race on any tires it has: stock,
  sports, a racing compound, simulation or the arcade's racing and drift sets.
- Custom cameras: build your own race views in the camera editor (chase, hood,
  cockpit) with your own field of view and mirror, and share them
- NTSC-U, PAL and NTSC-J discs, and the *Gran Turismo Concept* discs
- Playable on budget phones, 90 fps on the Quest 3, and an OpenGL ES renderer
  for old PCs without Vulkan

### Mods

- [Race displays and cameras](docs/OVERLAYS.md) with optional timing towers,
  radar, shift lights and offline replay direction
- Texture packs at any resolution. Dump the game's textures from the Mods
  screen, edit them, and reload them live without restarting. You can convert
  PCSX2 texture packs too.
- New cars at the dealers, in the arcade and online, electric ones too
- Your own GT Mode events and championships with the Event creator, with a
  pool of up to 32 opponents per race, shared as a .zip
- Your own music as race songs (MP3, FLAC, WAV or Ogg)
- Import and export saves for a real PS2 or PCSX2 memory card, plus a save
  editor

### Smaller stuff

- Extra views: bumper with no mirror, far chase, free look on the right stick,
  and the driver's view of any car in replays
- mph or km/h on any disc
- Suspend a race from the pause menu and finish it later, even after closing
  the game
- Skip songs from the pause menu, or with a button combo mid-race
- Full detail on distant cars, and the showroom's detailed wheels in races
- Replay effects (blur, heat haze, vignette) on or off
- A Car database with torque curves, a Movie theater and a Music jukebox
- Background input, for playing with the game on a second monitor
- A disc library for switching discs, and a save folder you can sync between
  devices
- In-game updates, Discord status, F12 screenshots

All of it is optional. Turn it off and it's GT3 as it was.

## FAQ

**Is it an emulator or a recomp?** Neither. It's a native port with no PS2
code in it at runtime ([What is this?](#what-is-this)).

**Do I need a PS2 BIOS?** No, just your disc image.

**Will it run on my PC or phone?** Probably. Most PCs from the last 15 years,
Apple Silicon Macs (macOS 12 or later), Android 7 or later and iOS 16 or later.
On phones the defaults are lighter settings.

**Can I play online with friends on other devices?** Yes. PC, Mac, Linux,
Android and Quest players can race together, on any region's GT3 disc
([Online](#online)).

**Can I use my PCSX2 texture packs and saves?** Yes. Convert packs from the
Mods screen, and import saves or PCSX2 memory cards from the Load game page
([Saves](#saves)).

**Is it finished?** The whole game is playable. The few differences from the
original are [listed below](#differences-from-the-original).

**Where can I find the log?** Go to Settings → Disc & saves → Open log folder.
For a fix, include the steps to reproduce the problem and how you tested the change
in your [pull request](CONTRIBUTING.md).

**Is it free?** Yes. It's open source, with no account and nothing to buy.

## Installing

Download the package for your system from the
[Releases](../../releases) page. Each release lists `SHA256SUMS`, and every
file carries a build attestation: `gh attestation verify <file> --repo
matt-pulsipher/GT3-revisited` checks that it was built by this repository's workflow from
the tagged source. The packages are not signed with a developer
certificate, so the first launch needs one extra step:

- **Windows**: unzip and run `gt3r.exe`. If SmartScreen says "Windows
  protected your PC", choose **More info → Run anyway**. 3D runs on Vulkan,
  or on GPUs without it (e.g. GeForce 400/500, Intel HD 2000–4000) on OpenGL
  ES through ANGLE, which the package includes.
- **macOS** (Apple Silicon, macOS 12 or later): unzip and move `gt3r.app`
  to Applications. On the first launch macOS says it cannot verify the app;
  open **System Settings → Privacy & Security**, scroll down and choose
  **Open Anyway** next to GT3 Revisited. Later launches open normally.
- **Linux** (x86_64): extract `gt3r-linux-x86_64.tar.gz` and run `bin/gt3r`, or
  download `gt3r-x86_64.AppImage`, make it executable (Properties → Permissions,
  or `chmod +x`) and open it. 3D needs a Vulkan
  driver (Mesa's `mesa-vulkan-drivers` on AMD / Intel, or your GPU vendor's),
  or on older GPUs without Vulkan, OpenGL ES 3.0 (Mesa, or NVIDIA's legacy
  drivers).
- **Android** (7.0 or later, arm64 or x86_64): open the `.apk` on the device
  and allow installing from that source when asked. In countries where
  Android requires verified developers for sideloaded apps, use Android's
  advanced install flow for unverified apps (Developer options) or install
  with `adb install gt3r-android.apk`.
- **Meta Quest** (verified on Quest 3; Quest 2, 3S and Pro untested): turn on
  developer mode for the headset in the Meta Horizon phone app, then install
  `gt3r-quest.apk` from a computer with `adb install gt3r-quest.apk` (or
  SideQuest / Meta Quest Developer Hub). Copy your disc image into the
  headset's **Download** folder over USB. The game is in the library under
  **Unknown Sources**. Details: [VR](docs/dev/VR.md).
- **PC VR** (Windows x64, Quest Link, SteamVR or any other OpenXR runtime): use
  `gt3r-windows-x64-vr.zip` in place of the Windows package. Start your headset's
  software first; with no headset the game opens in its window. With both Meta's
  software and SteamVR installed, **Settings → VR → Headset software** picks one.
  Wheels, pads and VR controllers all drive, and the window shows what the headset
  shows. Bind **Recenter view** to a wheel button in **Settings → Controls**, or
  press F9. Details: [VR](docs/dev/VR.md).
- **Steam Frame and other arm64 Linux** (headsets, and arm64 computers such as a
  Raspberry Pi or an ARM laptop): download `gt3r-linux-arm64-vr.AppImage`, make it
  executable (Properties → Permissions, or `chmod +x`) and open it. In a headset it
  plays in VR; with no headset it opens in its window like the other packages. If it
  doesn't start, run it with `--appimage-extract-and-run`. Choose the disc on the
  game's own folder page, which also lists memory cards and USB drives.
- **iPhone and iPad** (iOS 16 or later): there is no package, because an iOS
  app has to be signed for the device it runs on. Build it on a Mac and install
  it with Xcode and your own Apple ID; a free account is enough
  ([Building](#building)). With a free account the installed app stops opening
  after 7 days: installing it again renews it, and your saves and settings stay.

Direct links to the newest release, always the same:
[gt3r-windows-x64.zip](https://github.com/matt-pulsipher/GT3-revisited/releases/latest/download/gt3r-windows-x64.zip),
[gt3r-macos-arm64.zip](https://github.com/matt-pulsipher/GT3-revisited/releases/latest/download/gt3r-macos-arm64.zip),
[gt3r-linux-x86_64.tar.gz](https://github.com/matt-pulsipher/GT3-revisited/releases/latest/download/gt3r-linux-x86_64.tar.gz),
[gt3r-x86_64.AppImage](https://github.com/matt-pulsipher/GT3-revisited/releases/latest/download/gt3r-x86_64.AppImage),
[gt3r-android.apk](https://github.com/matt-pulsipher/GT3-revisited/releases/latest/download/gt3r-android.apk),
[gt3r-quest.apk](https://github.com/matt-pulsipher/GT3-revisited/releases/latest/download/gt3r-quest.apk),
[gt3r-windows-x64-vr.zip](https://github.com/matt-pulsipher/GT3-revisited/releases/latest/download/gt3r-windows-x64-vr.zip),
[gt3r-linux-arm64-vr.AppImage](https://github.com/matt-pulsipher/GT3-revisited/releases/latest/download/gt3r-linux-arm64-vr.AppImage).
The game's **Download update** uses them.

**Nightly builds**: the [nightly](../../releases/tag/nightly) prerelease holds
the newest `master` that passed its tests, rebuilt each day it changes, for
trying fixes before they are released. It may have bugs the releases don't. It
plays online with the releases of its x.y, uses the same settings and saves, and
tells you when a newer release is out, but not about newer nightlies. On Android,
going back from a nightly to an older release means uninstalling first.

Or build it yourself ([Building](#building)); a build from source needs none
of the steps above.

## Running

You need a disc image of *Gran Turismo 3 A-Spec* or *Gran Turismo Concept*.
The NTSC-U, PAL and NTSC-J releases of GT3 are verified; the list, and the
Concept discs, are in [COMPATIBILITY](docs/COMPATIBILITY.md). Use a `.iso` image or a `.chd`
created from it with `chdman createdvd`.

```bash
gt3r                                  # first run asks for your disc image
```
```bash
gt3r "/path/to/Gran Turismo 3.iso"    # or pass it directly
```

You can also drag the `.iso` or `.chd` onto the window. On Android and the Quest, choose
**Open disc image** and pick the file ([android/README.md](android/README.md)). On
iOS, **Open disc image** shows the Files app's picker: the image can be anywhere it
reaches (On My iPhone, a network share, another app's folder) and is read where it
is, never copied. The disc library remembers each image you open. Choose the current disc
in the launcher header or go to **Settings > Disc & saves** to switch to another disc's
title menu. If the remembered disc is missing at startup, the first screen identifies the
file and lists the discs that are still available.

The opening movie leads to the title menu. Press Cross or Start to skip the movie.
Press **Select** on the title menu or tap **GT3R menu** to open Revisited.

| Game | Setup & tools |
|---|---|
| **Play** returns to the game | **Settings** covers display, sound, input, discs and online play |
| **Quick race** starts an event or a custom grid | **Controls** opens device assignment and bindings |
| **Time trial** includes saved replays | **Mods** shows the number of active mods |
| **Online battle** connects over the internet or a LAN | **Saved games** lets you select or edit a GT Mode game |
| **Event creator** builds GT Mode events | **Save editor** opens a game for editing |
| **Car database** lists specs, curves, parts and event eligibility | [**RetroAchievements**](#retroachievements) tracks progress in Casual Mode |
| **Resume race** appears for suspended races | **Developer tools** includes the asset browser, viewers and test screens |

Choose **Developer tools → Music & movies** to open the **Music jukebox** or **Movie theater**.

Move up from the first row to reach the header with a controller. On a phone, swipe
either column to reveal lower rows. Tap once to stop a moving list, then tap a row to
open it. In Settings, drag a slider sideways to change its value or
swipe vertically to scroll the list. The **…** button opens additional actions.

In **Car database**, use **Search** (L2 or F) and the sort button (Square or S).
L1 and R1 or Page Up and Page Down jump ten cars. Left and right change tabs. Cross
moves into the details and Triangle returns to the list. On a touch screen, the list
and details scroll separately. **Index** shows more cars and opens the selected one
on a separate page. **Export** contains the car and wheel export actions.

Keys: **F11** toggles fullscreen and **F12** saves a screenshot to
`screenshots/` in the user data folder. In PC VR, **F9** recenters the view.

### User data folder

Settings, saves, replays, mods and screenshots live in:

- Windows: `%APPDATA%\GT3Revisited\GT3Revisited\`
- macOS: `~/Library/Application Support/GT3Revisited/GT3Revisited/`
- Linux: `~/.local/share/GT3Revisited/GT3Revisited/`
- Android: the app's private storage, shown in the Files app as **GT3 Revisited**
  (the Mods screen's **Open folder** goes there)
- iOS: the app's Documents, shown in the Files app as **On My iPhone › GT3
  Revisited** and in Finder when the device is connected (the Mods screen's
  **Open folder** goes there); a copy of the disc image can go there too

If a `portable.ini` file sits next to the executable (on macOS, next to
`gt3r.app`), all user data is kept beside it instead. Saves and replays can go
in another folder of your choice ([Saves](#saves)).

**Started from a launcher.** A launcher that installs the game and gives it a
data folder of its own (the `RECOMPLAUNCHER_DATA` variable) gets all of it:
settings, saves, replays, screenshots, logs and mods go there, with caches in
its `cache/` folder, instead of the folders above or a `portable.ini` folder.
Such a launcher installs updates itself, so the game only tells you when online
play needs a newer version ([Updates](#online)). A release package says how to start the game from one in
`recomplauncher.json`, beside the program.

| In the folder | |
|---|---|
| `config.ini` | settings (below) |
| `device_test.ini`, `device_test_current.ini` | the last completed recommendation and the last test of your own settings, respectively |
| `saves/` | GT Mode saves (below), unless Settings chooses another save folder; a folder per region and per disc of its own ([COMPATIBILITY](docs/COMPATIBILITY.md#the-disc-library)) |
| `replays/` | saved replays (`.gt3replay`), listed by the Replay Theater and Time trial; in the save folder too, by disc as `saves/` |
| `mods/` | installed mods ([MODDING](docs/MODDING.md)) |
| `music/` | your own race music (below), unless Settings chooses another folder |
| `music_playlist.txt` | your songs' playlist (their order and check marks) |
| `music_songs.txt` | your songs as the last scan found them, and how loud each is (so the next start has them at once and opens only new and changed files) |
| `screenshots/` | F12 screenshots |
| `gt3r.log` | this session's log, for troubleshooting (Settings → Disc & saves → **Open log folder**); it starts with the version and what it was built from; after a crash it ends with why the game closed. Your home folder shows as `~` and your user name as `<user>`; it stops at a few MB |
| `gt3r.prev.log` | the session before this one's log (the one that crashed, once you start the game again) |
| `vulkan_pipelines.cache` | the graphics driver's compiled shaders, so races start sooner (safe to delete; `cache/` under a launcher) |

### Your music

Your own MP3, FLAC, WAV and Ogg files can play as race songs: choose their folder
in **Settings → Audio → Music folder** (or copy them into `music/`) and they
play in place of the disc's. The **Both** and **Original** tabs in the game's
**Options → Favorite Music List** mix them with the disc's or go back to it. In
races, the pause screen's L1 / R1 skip songs. Step by step: [MUSIC](docs/MUSIC.md).

### Settings

Open **Settings** from the launcher, the first-run screen or `--screen settings`.
Use Up/Down to choose an option, Left/Right to change it and Cross to open
it. L1/R1 changes sections. Triangle goes back.

In **Settings** and the **Save editor**, Tab and Shift-Tab cycle through
sections. Escape closes an open dialog or detail page first. From a row,
Escape moves to the section list. Use Up/Down to browse sections, Return
or Right to enter the options, or Escape again to go back. Returning to
the same section keeps your place.

Settings are saved immediately. Only the 3D renderer needs a restart.
The Options menu on the title screen works as in the original game.

**Settings → Display → Car reflections** lets you turn reflections of the
passing scenery on or off. Automatic shows which one the game will use.
**Car reflection method** controls how strongly the paint and glass reflect.

On Android and desktop, open a disc and go to **Settings → Display → Performance benchmark**.

- **Find recommended settings** runs a wet Route 5 race with dynamic resolution on.
  It tries a lower resolution before giving up car reflections. Automatic settings
  use the result right away. Your manual choices stay in place.
- **Test current settings** runs the same race with your choices, including
  resolution. You can compare the two runs side by side without changing anything.
- **Apply recommended settings** replaces manual choices for the settings the
  benchmark tested, sets 3D resolution to Auto and turns on dynamic resolution.
  It stays gray until there is a recommendation to apply. Run **Find** again
  after upgrading from an older benchmark that did not tune resolution.

You can also edit `config.ini` by hand. Keys marked *(file)* appear only there.

| Section / key | Values | |
|---|---|---|
| `[game] disc` | path | disc opened at startup |
| `[game] recent1`..`recent32` | paths | the disc library, most recently opened first |
| `[disc_library]` | | what each library disc is, as of when it was last opened |
| `[game] new_car_asm`, `new_car_tcs` | `stock` / `off` | the ASM and TCS of cars you buy or win in GT Mode (and the save editor's, and GT Concept's garage cars): stock (default), as the game delivers them, or off, Level 0 on the car's Setting page. The car still counts as a normal car in events (Settings → General → New cars) |
| `[app] start` | `game` / `hub` | start with the game, or in Developer tools |
| `[video] fullscreen` | `on` / `off` | desktop window mode (F11) |
| `[video] aspect` | `16:9` / `4:3` / `fill` | the game's picture: 16:9 (default), 4:3 like on a 4:3 TV, or the whole screen (races use its full width; menus and movies stay 4:3) |
| `[video] gamma` | `0.5`..`2.0` | the whole picture lighter (higher) or darker (lower) in its shadows and middle tones, black and white unchanged; default `1`, GT3's colors (Settings → Display → Gamma, with a row to reset it). Screenshots keep GT3's colors |
| `[video] vsync` | `1` / `0` | wait for the display refresh |
| `[video] frame_rate_target` | `30` / `60` / `90` / `120` / `unlimited` | Settings → Display → Frame rate target. 30 fps can save battery. 30 and 60 fps aim for 60 input samples per second. 90 and 120 fps appear on matching displays. The simulation stays at 60 Hz. Unlimited still respects VSync. Defaults to 60 on Android phones and tablets, unlimited elsewhere. Older `limit_60fps` values map to 60 (on) or unlimited (off). VR follows the headset. |
| `[video] thermal` | `auto` / `off` | Settings → Display → Thermal control (Android phones and tablets). Automatic, the default, limits Unlimited to the display's fastest mode and can lower high targets to 60 fps as the device warms up. It tries faster rates again as the device cools. Your frame rate target stays the same. |
| `[video] show_fps` | `on` / `off` | the frame rate in a corner of the screen (default off) |
| `[video] msaa` | `auto` `1` `2` `4` `8` | 3D anti-aliasing (clamped to the GPU); default `auto`: the performance benchmark's choice, else 4, 2 on phones, tablets and the Quest (Android, iOS) |
| `[video] anisotropy` | `1` `2` `4` `8` `16` | anisotropic texture filtering (`1` = off); default 4 |
| `[video] texture_compression` | `on` / `off` | large textures (512 x 512 and up, without transparency: high-resolution mod cars, texture packs) take a quarter of the video memory, for a slight loss of quality; default `off`. Each GPU is tested before it is used, and stays uncompressed if it draws them wrong |
| `[video] render_scale` | `auto`, `0.5`..`4.0` | 3D resolution as a fraction of screen size. Auto starts at the benchmark's measured resolution when available. Above `1.0` the 3D views render larger and are scaled down (supersampling), up to 16384 pixels a side |
| `[video] dynamic_resolution` | `on` / `off` | Adjusts 3D resolution between 50% and `render_scale`. With Auto the benchmark can allow 35%, the upper limit is full resolution (up to 1440 lines on mobile), and the next race starts where the last one ended (`dynamic_start`). Defaults to on for phones, tablets and benchmark-calibrated Auto |
| `[video] car_detail` | `auto` / `original` / `high` / `full` | the cars' models in races: `original` GT3's, distant cars switching to simpler models; `high` more cars keep their full detail while your device holds 60 fps; `full` every car in full detail at any distance. Default `full`, `high` for phones and tablets (an earlier `full_car_detail = on` reads as `full`, `off` as `original`) |
| `[video] generate_mod_lods` | `on` / `off` | with `car_detail` at `original` or `high`: simpler far models made as a race loads for mod cars of more than 20,000 triangles that bring none of their own; default `off` |
| `[video] showroom_wheels` | `on` / `off` | close cars in races get the car menus' detailed rims and tires; `off`: GT3's race wheels. Default on, off for phones and tablets |
| `[video] car_reflections` | `auto` / `on` / `off` | Reflect passing scenery on cars in races. Auto follows the performance benchmark and defaults to on. Off uses a sky and ground gradient |
| `[video] car_reflection_method` | `auto` / `pixel` / `triangle` | how strongly each spot of a car's paint and glass reflects: `pixel` spot by spot as GT3 weighs it (a little more GPU time; needs Vulkan or Metal, else drawn as `triangle`), `triangle` estimated over each triangle as the car loads. `auto`: `pixel` on computers, `triangle` on phones and tablets. Cars take it as they load; changing to `pixel` from a start without it takes effect at the next start |
| `[video] sharp_menu_models` | `on` / `off` | cars and prizes in the menus at the screen's resolution; `off`: at the game's own 640x448, like the menu art. Default on; phones and tablets keep license cards and trophies at 640x448 |
| `[video] heat_haze` | `on` / `off` | GT3's heat shimmer over some trackside camera shots in replays, on some courses. Default off |
| `[video] depth_of_field` | `off` / `standard` / `high` | GT3's soft focus in replays and demos, on some courses. `standard`: GT3's own blur; `high`: smoother on sharp screens, slower. Default off on phones and tablets, high elsewhere |
| `[video] replay_vignette` | `on` / `off` | GT3's darker picture corners in replays and demos, on some courses. Default on |
| `[video] replay_trail` | `on` / `off` | GT3's fading afterimage after some camera cuts in replays. Default on |
| `[video] gpu` | `auto` / `gles` / `gles_driver` / `0` | the 3D renderer: `auto` = SDL_GPU (Vulkan, Metal), or OpenGL ES where the GPU has no Vulkan (Windows, Linux); `gles` = OpenGL ES first; `gles_driver` = the same on Windows with the graphics driver's OpenGL ES rather than ANGLE; `0` = 2D-only (restart required). Settings offers only the kinds of OpenGL ES that open on the computer |
| `[video] original_res` | `on` / `off` | *(file)* races at the PS2's 640×448 in a 4:3 frame |
| `[video] original_filter` | `nearest` / `bilinear` | *(file)* upscaling filter for `original_res` |
| `[video] car_shadows` | `on` / `off` | *(file)* |
| `[audio] device` | device name | output device (Windows, macOS, Linux); absent: the system default. A device that isn't connected plays on the default until it is |
| `[audio] music_volume`, `sfx_volume` | `0.0`..`1.0` | |
| `[audio] surround_cue` | `on` / `off` | GT3's rear-channel phase cue for Pro Logic decoders |
| `[music] folder` | path | your music folder (absent: the user data folder's `music/`; Settings → Audio) |
| `[saves] folder` | path | the save folder for `saves/` and `replays/` (absent: the user data folder; Settings → Disc & saves). On Android, a folder picked there (not a path) |
| `[music] show_song` | `on` / `off` | the race song on the pause screen, with L1 / R1 to skip (default on) |
| `[music] next_race` | `next` / `same` | Music at race start. Advance the playlist (default) or restart the last track at the start of a race or replay. (Settings → Audio → Next race starts with) |
| `[music] race_song` | text | the race song playing last (`disc:` or `yours:` and its id), for `next_race = same` |
| `[race] views` | `all` / `gt3` | race views: GT3's plus bumper without mirror and far chase, or GT3's only (Settings → Cameras); your own cameras follow either |
| `[race] view_1p`, `view_2p` | `bumper`, `bumper_no_mirror`, `chase`, `chase_far`, `roof`, `orbit`, `custom:<id>` | Each player's last driving view, remembered across restarts. The first race starts in-car with the mirror. |
| `[race] camera_shake` | `on` / `off` | GT3's in-car vibration (Settings → Cameras) |
| `[custom_camera<n>]` | `id`, `name`, `enabled`, `mount`, `x` `y` `z`, `yaw` `pitch` `roll`, `body_roll`, `fov`, `car`, `hud`, `mirror`, `mirror_x` `mirror_y` `mirror_size` | your own race cameras, one section each in the camera button's order (Settings → Cameras; made in its camera editor). `mount` (the editor's Anchor): `follow` / `body` / `hood` (seated by the car's own shape) / `incar` (the driver's seat); `body_roll` 0..100: how much the view rolls with the car's body roll (0 level); `car`: `shown` / `hidden` (shown fades the car out while a camera on or in it looks back across it). Keys: [race/custom_cameras.h](src/race/custom_cameras.h). Export all cameras / Export this camera write the same sections to a camera file (`.ini`) that Import cameras adds from, on any device. In a VR headset a camera sets where you sit and which way you face; you look up, down and around with your head |
| `[cameras] preview_course`, `preview_car`, `preview_paint` | labels, paint index | the camera editor's race: the course and car of your last race |
| `[race] units` | `kmh` / `mph` | speed unit in races and menus (absent: the disc's, mph on the North American disc, km/h on the European and Japanese ones) |
| `[race] split` | `auto` / `horizontal` / `vertical` | 2P split: as GT3 (default; top and bottom, side by side when GT3's Options set 16:9), top and bottom, or side by side (Settings → General → Split screen) |
| `[race] analog_response` | `linear` / `original` | sticks, triggers, wheels, touch and tilt: a linear response (default) or GT3's DualShock 2 curves (Settings → Controls) |
| `[input] background` | `on` / `off` | desktop: controllers and wheels keep driving the game while another window is in front, e.g. on a second monitor (default off; Settings → Controls). The keyboard works only in the game's window |
| `[player1]`, `[player2]` | `controller` (auto, a device name, or keyboard), `keyboard`, `race`, `rumble` (auto, modern, gt3), `rumble_strength` (0..2, default 1.00); `phone_vibration` (player 1, Android) | see [INPUT](docs/INPUT.md#controller) |
| `[player1.actions]`, `[player2.actions]` | `next_song`, `previous_song` | the song controls' chords ([INPUT](docs/INPUT.md#song-controls)) |
| `[ffb]` | see [INPUT](docs/INPUT.md) | DualSense/Xbox triggers and wheel force feedback |
| `[touch]` | see [INPUT](docs/INPUT.md#touch-controls-phones-and-tablets) | on-screen controls on phones and tablets; Customize layout moves, resizes and hides each one |
| `[online] server` | host name | relay server (default `gt3r.gameversions.com`; set in the lobby) |
| `[online] update_check` | `on` / `off` | ask the official server for a newer version at startup (Settings → General) |
| `[options]` | | the game's own Options menu (set in game); ours: `music_source` (`original` / `custom` / `both`; unset: `custom`) and `music_mix` (Both's `order` / `shuffle`), the music list's tabs |
| `[mods.<disc key>]`, `[mods]` | | each disc's mod choices, and earlier versions' ([MODDING](docs/MODDING.md)) |

### Saves

GT Mode keeps any number of saves in `saves/` (no memory cards). The title
menu's Load game / Save game / File Operation pages list them by name, with
day, credits, cars and completion, and let you start a new game, save under a
new name or over a save, rename, copy and delete. The game being played
autosaves after every race and continues at the next launch. A save that
cannot be read (damaged, or from a newer version) is never written over.

Choose **Settings → Disc & saves → Save folder** to store saves and replays
in another folder, including one synced across devices. On Android you can use
any folder the system picker supports. If the folder already contains saves,
the game uses those. Otherwise it copies your saves there. Your original saves
stay in place. Select **Use default save folder** to switch back.

Let your files finish syncing before you switch devices. Playing the same
save on two devices at once can create conflicting copies.

**Save editor** (main menu) changes a save of the disc's region: credits,
prize money, the day, races, wins and trophies, the endings seen; the garage
(add any car of the game in any paint, remove a car, choose the active car, set
a car's paint, odometer, engine, oil and dirt); each license test's medal; each
race's best place and the championships won; the arcade's courses and car
levels. Numbers change with Left/Right or a number pad (keyboard digits work
too). Nothing is written until **Save** (Start); leaving with changes asks
first. The game being played takes the changes at once. Medals and results are
set as chosen; **Receive prize cars** (on the Licenses and Races pages) then
gives the prize cars they have earned and the save has not received yet, each
picked the way the game picks it.

**Saves from and to the PS2 original:** on the Load game and File Operation
pages, "FROM A FILE" imports a save from anywhere (a GT3 Revisited `.sav` or
a PS2 save), and "Export to PS2" in a save's menu asks for the format: a
`.psu`, a PCSX2 `.ps2` card image or a raw save (`.raw`), then where to put
it. The raw save is the bare game data file that save editors
such as [GT3SaveEditor](https://github.com/zyzalfors/GT3SaveEditor) open; an
edited one imports like any other save. Home → Trade and the arcade's Load Garage take a
friend's save the same way. Each release of the original reads only its own
save, and saves go to and from your disc's: `BASCUS-97102GAMEDATA` (NTSC-U,
both discs), `BESCES-50294GAMEDATA` (PAL) or `BISCPS-15009GAMEDATA`
(NTSC-J). A Gran Turismo Concept disc's saves work the same way, under that
release's own name (`BESCES-50858GAMEDATA` for the European Tokyo-Geneva; the
others are in [docs/COMPATIBILITY.md](docs/COMPATIBILITY.md)). `gt3tool`
converts on the command line too (it needs your disc for the game data):

```text
gt3tool save-import <iso> <ps2 save> <saves folder>/name.sav
gt3tool save-export <iso> <saves folder>/name.sav <out.psu | out.ps2 | out.raw | out folder> [--lang=XX]
```

On a PAL disc, `--lang` picks the language the original starts in with the
exported save: `BR` (British English, the default), `FR`, `GR`, `IT` or `SP`.

`<ps2 save>` can be the data file (`BASCUS-97102GAMEDATA` etc., under any name,
e.g. a `.raw`), its save folder, a PCSX2 folder memory card, a `.psu`
(uLaunchELF / EMS export) or a PCSX2 `.ps2` / `.mcd` card image (8 MB, read
only). The export writes a `.psu`, a new 8 MB `.ps2` card image holding just
this save, the data file alone (`.raw`) or a folder
`<out>/BASCUS-97102GAMEDATA/` (or the PAL / NTSC-J name). To move a save onto a PCSX2 card you already
use, import the `.psu` with a memory-card manager. Compressed `.max` / `.cbs`
saves (Action Replay, CodeBreaker) are not read; convert them to `.psu`
first.

Carried over: credits, days, races / wins, prize money, the garage (parts,
settings, paint, wheel, odometer, oil, dirt), the wheel inventory, license
medals and best times, race results, prizes, trophies, arcade progress,
time-trial records (arcade and per course), machine-test rankings and the
last name entered for a record. Setting files on the card and a championship
saved between rounds are not carried. Keep a copy of your card before
writing to it. Details: [GT_MODE](docs/dev/GT_MODE.md#saves).

### Online

**Online battle** uses Revisited's own network play. Up to 16 players race on
separate machines, with CPU cars filling a grid of up to 32. Open it from
the main menu. The disc's Arcade shortcut opens the same lobby.

- **Create session** shows a code such as `ABCD-EFGH`; the others choose
  **Join with code** and type it. No port forwarding is needed: players
  connect directly where they can, and otherwise through the relay server,
  `gt3r.gameversions.com` by default (UDP 47631). Another server can be set
  under **Relay server** in the lobby.
- **Community Servers** lets you save multiple addresses. Choose **Add server**
  and enter the address your group shared. On a server with discovery enabled,
  **Browse public races** shows compatible open rooms. A new session starts
  private. Hosts can choose **List publicly** and confirm **Anyone on this server**.
  Restricted servers show **Request membership** or **Enter membership invitation**.
  Use the 32-character invitation here. A race code works only after admission.
  To use your membership in another game, choose **Link membership → Generate link code**.
  Select the same server in the other game and enter the code under **Link membership**
  within five minutes. Desktop Recomp Launcher includes the private `community/` folder
  in save sync. Restoring it restores access for that game. Keep it out of shared backups.

  For troubleshooting, choose **Settings → Disc & saves → Export diagnostics**.
  Review the contents, then select **Create local ZIP**. The `diagnostics/` folder in
  the game data folder gets build and disc details, active mod IDs and versions,
  selected video settings and filtered events from available logs. No files are
  uploaded. Server keys, logins and raw logs are excluded. You can attach one GT Mode
  save or replay for the open disc (64 MiB limit). Attachments can include player
  names. If you shared a backup, give the operator the public number from **Link
  membership → Copy key number** so they can revoke that key and all synced copies.
  Other linked keys keep working.

  Stock servers require all mods for this disc to be disabled. This includes private sessions.
  Use **Report player** in the lobby to send a complaint to that server’s operator.
  [Run a server for your group](tools/gt3r-relay/README.md).
- **Host a race** and **Join by address** work without a server, on a LAN
  or with UDP port 47630 forwarded to the host.
  Pick a lobby listed under the relay server to join it directly.
- The host opens **Course** with Cross. Up and Down preview courses. L2
  or F opens **Find**. Accepting a search narrows the list. Cross or
  **Use course** applies the highlighted layout and returns to the lobby.
- Before guests ready up, the host sets [Race display mods](docs/OVERLAYS.md#online-races)
  under **Race rules**. **Off** is the default. **Player only** allows instruments
  and timing. **Full** also allows radar and standings.
- Square opens **Change car** at the current maker or class. L1 and R1
  switch indexes. Open a group and use Up and Down to browse. Left and
  Right change paint. Cross returns the chosen car to the lobby. Triangle
  goes back one level. Canceling from the index leaves your car unchanged.
- The pictures below the grid open **Course** and **Change car** when
  available. On touch, tap **Race rules** or **Your car** to switch lists.
- L2 and R2 page through a long grid without moving focus away from your
  settings. You can also drag the grid or scroll over it. Start focuses
  **Ready** or **Start race**. Press Cross to confirm.
- Every car of the game can race, none locked: chosen by maker, by class, or from
  your GT Mode garage. The classes are the arcade's C, B, A, S and rally cars: its
  class lists' cars (raced as the arcade does), and every other car by its weight
  per power, as GT3 classes garage cars.
- The host's **Car rules** limit the cars: each player's favorites (Select on the
  car page marks one), class, production or race cars, drivetrain, NA or turbo,
  stock cars only, stock settings only, which tires, a power limit, mod cars. The car page can list only the cars allowed. The host can also turn on
  **Tire wear**.
- Each player chooses their car's **My tires** (the sets the tune shop sells for it;
  an arcade car's racing or drift tires too) and can change its **Car setup** in
  the lobby, within the ranges its parts allow, as in GT Mode's settings menu.
  The lobby remembers them per car; a GT Mode garage car keeps its own.
- A GT Mode car races only with parts and settings the game's tune shop and
  settings menu can give it; any other setup (an edited save, say) is refused.
- **Stability control (ASM)** and **Traction control (TCS)** are your own
  choice, on the start page or in the lobby. They are the same switches as
  the Options menu's driver's assist page, so a change in one place applies
  everywhere.
- Every lobby page works with a mouse, touch or a VR controller's pointer too.
- The host can choose a **mod course**. If you need it, the lobby shows the
  name and size and offers **Download** or **Leave lobby**. Everyone needs
  the same course before the race can start. The game keeps the download
  for next time. A different course with the same label stays untouched.
- Mod car downloads are optional. If you skip one, a stock car stands in.
- If a mod came from the in-game GameBanana browser, you can choose
  **GameBanana (full ZIP)** or download from the host or player. A ZIP
  can include several mods. The game installs only the requested items
  after verifying that they match the lobby's version. If the file changed
  or disappeared, you can still use the player transfer when available.
  Both routes keep the original file ID for the next time you share it.
- Courses, cars, wheels and liveries each have a **128 MiB** package limit.
  Player transfers through the relay are limited to **32 MiB**. Joining
  by code can still give you a direct connection. For larger courses, use
  GameBanana when offered, install the matching mod first or connect directly.
- Players on any Gran Turismo 3 release (NTSC-U, PAL or NTSC-J) race together.
  Any other disc, such as a Gran Turismo Concept release or a modified copy,
  races only against the same disc: the host turns other players away and
  names both discs. A Gran Turismo Concept disc races online on its own
  physics.
- The other players can see your IP address, as in any peer-to-peer game.
- **Updates.** At startup the game asks the official server whether a newer
  version exists. That is one small message with the game's version and
  platform (Windows, macOS, Linux, Android or other), nothing else.
  - When a newer version exists, a dialog says so once per version:
    **Download update** downloads the package for your system, **Later**
    keeps playing, and **Release notes** opens the release page. A badge in
    the main menu's title bar opens it again.
  - Joining by code requires the same major and minor version. For example,
    0.11 and 0.12 players race separately. A game below the relay's minimum
    version shows "Update required to play online" when you open Online battle.
  - Offline play is never blocked. Host / Join by address needs the same
    version on both machines.
  - Turn the startup check off under Settings → General ("Check for updates at
    startup", or `[online] update_check = off`). **Check now** there asks on
    demand; **Download update** and **Release notes** are there too.
  - Started from a launcher that installs updates itself (it sets
    `RECOMPLAUNCHER=1`), the startup check still runs, but only "Update
    required to play online" is ever shown, with an **OK** button: update from
    the launcher. A newer release that online play doesn't need shows nothing.
    Settings → General calls the check **Online version check** and has no
    **Download update** or **Release notes**.

How it works, and how to run your own relay: [ONLINE](docs/dev/ONLINE.md).

### RetroAchievements

Select **Setup & tools → RetroAchievements** on the home menu and sign in. You can also
open **Settings → General → RetroAchievements → Casual Mode**.
Open the same page to see each achievement's description and progress.
Use the first row to switch between **All**, **Locked** and **Unlocked**.
Hardcore and leaderboard submissions are disabled.

Use a US, European or Japanese Gran Turismo 3 disc. Gran Turismo Concept
is not supported.
RetroAchievements checks your [disc hash](https://retroachievements.org/game/2830/hashes)
and supplies the current set and your previous unlocks. Wait for the unlocked
count before starting a challenge. Live play counts once the set has loaded.
Replays and demonstrations do not earn achievements. Loading a save does
not replay past wins.

Signing in shares game activity and unlocks with RetroAchievements.
**Remember me** saves your username and a login token on this device.
Your password is never saved. Use **Sign out** before sharing a desktop
profile or portable installation. If the connection drops, keep the game
open until pending unlocks sync. RetroAchievements may show an
[Unknown Emulator warning](https://docs.retroachievements.org/general/recomps-and-decomps#registering-your-user-agent)
until it recognizes this app's name.

When testing a fix, note the disc region, game version and achievement name in your pull request.
Keep login files and account details private.

### Discord

Your Discord profile can show that you're playing GT3 Revisited, with what
you're doing: "Arcade race · Tsukuba Circuit", then your car, lap and place.
It's off until you turn on **Show what you're playing** under Settings → General
(`[discord] status = on`).

- The game talks only to the Discord app on the same computer. It sends
  nothing when Discord is closed, and nothing over the internet itself.
- Windows, macOS and Linux (including Discord's Flatpak and Snap packages).
  Phones and Meta Quest headsets don't have it.
- **Show the join code** (`[discord] join_code = on`) adds the session code
  to the status while you're in an online battle through a relay server
  ("Hosting · Code ABCD-2345"), so friends can join you with it. It's off
  until you turn it on, since anyone who can see your profile can read it.
- In an online battle through a relay server, your profile gets Discord's
  **Join** button, and you can invite friends from a Discord chat (the **+**
  next to the message box). Anyone who can see your status can join, as anyone
  with the code can. When you click Join (or accept an invite), GT3 Revisited
  opens Online battle from the main menus and joins through your friend's relay
  server. If you're already in another session, it asks you first. If the game
  isn't running, Discord starts it (once it has run with the status on).
- **Join links**: opening `gt3r://join/ABCD-2345` (from a browser, a chat or a
  web page) does the same as Discord's Join: GT3 Revisited opens Online battle
  and joins that session, starting the game if it isn't running. Add
  `?server=relay.example.org:7650` to join through another relay server; the
  game shows that server's name and asks you before it joins. The
  game registers the link for you each time it starts on Windows, Linux and
  macOS, with or without the status on.
- `[discord] app_id` shows the status as another Discord application.

### Mods

Use **Browse Mods** to [find and install GameBanana mods](docs/MODDING.md#gamebanana-mods).
The **Mods** screen also installs mods from a .zip (**Install ZIP**, or drop
the .zip onto the window on a computer), turns them on and off, and removes
them. Mods live in `mods/` in the user data folder; **Open folder** opens it
(on Android and iOS, in the Files app). A mod can replace any file of the game, add
music, or add cars, defined in small text files, that appear at the dealers,
in the arcade and online. Texture packs replace the game's textures with PNG
pictures at any size: **Save textures** saves the disc's textures to start from,
and **PCSX2 pack** turns a texture pack made for PCSX2 into a mod. The car and
course viewers export models for Blender. See [MODDING](docs/MODDING.md).

## Differences from the original

- **Saves** are files on your computer instead of memory-card slots; the
  memory-card pages are replaced by a save list on the same artwork. PS2
  saves move both ways (above).
- **Online battle** uses UDP. Revisited does not support PS2 i.LINK connections.
- **Physics** runs at 60 steps a second on every disc, with the rules of the
  disc's release; races, replays and the disc's demonstrations play out as in
  the game ([PHYSICS](docs/dev/PHYSICS.md), European and Japanese discs:
  [COMPATIBILITY](docs/COMPATIBILITY.md)). Electric mod cars race with an
  electric drive of our own, which GT3 has no counterpart of
  ([MODDING](docs/MODDING.md)).
- A few presentation details are measured from captures rather than
  specified exactly, and a few effects that come from PS2 microcode are
  approximated ([RACE](docs/dev/RACE.md#known-gaps),
  [GT_MODE](docs/dev/GT_MODE.md#what-is-left-against-the-original)).
- Added on top, all optional: the main menu, Quick race, extra race views,
  widescreen and high refresh rates, touch controls, modern controller
  features and mods.

## How it's built

The disc's file formats are documented in [FORMATS](docs/FORMATS.md) and
[docs/formats/](docs/formats/), and how the game behaves is described per
system in [docs/behaviour/](docs/behaviour/) (physics, AI, GT Mode, menus,
race presentation, sound, music), with implementation notes in
[docs/dev/](docs/dev/). The specifications behind those pages, with the
original program's addresses, are in [docs/specs/](docs/specs/), and the
method in [REVERSE_ENGINEERING](docs/REVERSE_ENGINEERING.md). The engine is
verified against the original, side by side, with automated tests and with a
harness that runs the original's routines from your own disc against ours
([DIFF_HARNESS](docs/dev/DIFF_HARNESS.md)). It contains no game data or assets; all game
content is read from your own disc at runtime. The rules for contributions
are in [CONTRIBUTING](CONTRIBUTING.md).

## Building

Requirements: CMake 3.21 or later, a C++20 compiler, and SDL3 (3.4 or
later). Linux also needs the libcurl development package. CMake fetches
rcheevos and any missing SDL3 or zlib sources.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
```
```bash
cmake --build build -j
```

- **macOS**: `brew install sdl3 cmake` first, to skip the source build.
  Produces `build/gt3r.app`. If linking fails with "unknown architecture"
  in a `.tbd` file, your linker is older than your SDK: update Xcode / the
  Command Line Tools, or point `-DCMAKE_OSX_SYSROOT` at an older SDK.
- **Windows**: Visual Studio 2022 or later. `cmake -S . -B build` then build
  `gt3r`. SDL3 is fetched automatically, or install it with vcpkg. 3D uses
  Vulkan, or OpenGL ES 3.0 on GPUs without it: the driver's, or ANGLE's when
  `-DGT3R_ANGLE_DIR=<folder>` points at a folder with its DLLs and license
  (`pwsh packaging/angle.ps1` builds them into `angle\` with vcpkg;
  [RENDERING](docs/dev/RENDERING.md#opengl-es)).
- **Linux**: install your distro's SDL3 development package, or let CMake
  fetch and build it. Building SDL needs its window, audio and input
  headers; on Debian / Ubuntu (tested on Ubuntu 24.04):
  ```bash
  sudo apt install build-essential cmake ninja-build pkg-config zlib1g-dev libcurl4-openssl-dev libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxtst-dev libxfixes-dev libxkbcommon-dev libwayland-dev wayland-protocols libdecor-0-dev libegl-dev libgl-dev libvulkan-dev libdrm-dev libgbm-dev libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libibus-1.0-dev libusb-1.0-0-dev
  ```
  The 3D renderer uses Vulkan: install your GPU's Vulkan driver (Mesa's
  `mesa-vulkan-drivers` on AMD / Intel).
- **Android**: see [android/README.md](android/README.md).
- **iOS** (on a Mac with Xcode): CMake's Xcode generator, signed with your own
  team ID and a bundle identifier of your own (a free Apple ID works):
  ```bash
  cmake -S . -B build-ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_DEPLOYMENT_TARGET=16.0 -DGT3R_IOS_TEAM=<team ID> -DGT3R_IOS_BUNDLE_ID=<com.you.gt3r>
  ```
  Then open `build-ios/GT3Revisited.xcodeproj`, choose the `gt3r` scheme and
  your device, and Run. Where to find the team ID, the device's Developer
  Mode, installing from the command line and the simulator:
  [PLATFORMS](docs/dev/PLATFORMS.md#ios).

Targets: `gt3r` (the game), `gt3tool` (disc tools), `gt3r-relay` (online
relay server) and `gt3r_tests` (unit tests). Run the unit tests with `ctest --test-dir build`; set
`GT3R_DISC=/path/to/image.iso` to also run the tests that need game data.
Packaging and per-platform notes: [PLATFORMS](docs/dev/PLATFORMS.md). Please
read [CONTRIBUTING](CONTRIBUTING.md) before sending changes.

### Command line

```text
gt3r [disc.iso] [--hub] [--host | --join <code>] [--screen <id>] [--browse <vol path>] [--shot <out.png>]
     [--visible] [--headless] [--pace <n>|display|off]
     [--msaa <n>] [--render-scale <s>] [--no-gpu] [--gles] [--gles-driver] [--version] [--help]
```

- `--version` prints the version and what it was built from ([PLATFORMS](docs/dev/PLATFORMS.md#build-information)).
- `--help` lists the options, every screen id and the testing variables (`GT3R_*`).
- `--hub` starts in Developer tools (or set `start = hub` under `[app]`).
- `--host` starts in Online battle with a session created, and prints its code
  (`Session code: ABCD-EFGH`) when the relay server gives it. With no relay server set,
  it hosts by address and prints the port and LAN addresses instead.
- `--join <code>` starts in Online battle joining the session with that code.
- `--screen <id>` opens a screen directly. Home menu screens include `online`, `settings`,
  `mods`, `quickrace`, `race` (time trial), `database`, `saveeditor` and `achievements`.
  Developer tools include `browser`, `gt3menu`, `cars`, `courses`, `menu`, `text`,
  `sound`, `jukebox`, `movies` and `viewer`.
- `--browse <path>` opens the asset browser on a file in `GT3.VOL`.
- `--shot out.png` saves a screenshot after a few frames and exits. Scripted runs like this one
  run without a window; `--visible` shows it, `--headless` hides any run
  ([TESTING](docs/dev/TESTING.md#scripted-runs)).

On Android and iOS, put one argument per line in `args.txt` in the user data folder.

## Tools

`gt3tool` inspects and extracts data from your disc. Extracted output is for
your own modding and research only.

```text
gt3tool info    <iso>                      identify the disc
gt3tool ls      <iso> [dir]                list GT3.VOL
gt3tool extract <iso> <prefix> <outdir>    extract files (decompressed)
gt3tool tex     <iso> <vol-path> <outdir>  textures to PNG
gt3tool tex-dump <iso> <outdir>            every texture, named for texture packs
gt3tool model   <iso> <vol-path> <outdir> --gltf  a car, wheel or prize model as .glb
gt3tool wav     <iso> <vol-path> <out.wav> music to WAV
gt3tool bgm     <iso>                      list soundtrack
gt3tool car     <iso> <label>              a car's catalogue specs
gt3tool modcar  <iso> <car.ini | mod dir>  check and test-drive mod cars
gt3tool input   <iso> [seconds]            list controllers and their presses
gt3tool save-import / save-export          GT Mode saves from / to the PS2 (see above)
```

Run `gt3tool` without arguments for the full list.

## Documentation

- [ARCHITECTURE](docs/ARCHITECTURE.md): how the engine is organized
- [FORMATS](docs/FORMATS.md): the disc's file formats
- [docs/behaviour/](docs/behaviour/): how the original game behaves, per
  system (physics, AI, GT Mode, menus, race presentation, sound, music)
- [docs/specs/](docs/specs/): the research specifications, with program
  addresses; [REVERSE_ENGINEERING](docs/REVERSE_ENGINEERING.md): the method,
  [RE_TOOLKIT](docs/dev/RE_TOOLKIT.md) and [DIFF_HARNESS](docs/dev/DIFF_HARNESS.md):
  the analysis scripts and the comparison harness
- [INPUT](docs/INPUT.md): controller support and binding syntax
- [MUSIC](docs/MUSIC.md): playing your own music in races
- [MODDING](docs/MODDING.md): making and installing mods
- [COMPATIBILITY](docs/COMPATIBILITY.md): tested disc versions
- `docs/dev/`: implementation notes per area (race, GT Mode, physics, AI,
  online, rendering, movies, platforms)
- [CONTRIBUTING](CONTRIBUTING.md)

## License

GT3 Revisited's own code is released under the [MIT License](LICENSE).
Third-party components keep their own licenses (below).

## Legal

Gran Turismo is a trademark of Sony Interactive Entertainment. This project
is not affiliated with or endorsed by Sony or Polyphony Digital. It ships no
game data or assets. It exists for interoperability with your own
copy of the game: owning the game is required to play. Please do not open
issues or pull requests that contain game files, extracted assets, or the
original program's code in any form.

### Third-party components

- [Barlow](https://github.com/jpt/barlow) (Semi Condensed Medium, Condensed
  SemiBold), the font of our own screens (setup, main menu, settings, tools):
  Copyright 2017 The Barlow Project Authors, SIL Open Font License 1.1
  ([third_party/fonts/barlow/OFL.txt](third_party/fonts/barlow/OFL.txt)).
  It is compiled into the executable; the game's menus use the fonts from
  your disc.
- [PromptFont](https://shinmera.com/promptfont) v1.10 by Yukari "Shinmera"
  Hafner (based on Xolonium by Severin Meyer), the controller and keyboard
  button icons on our own screens: Copyright 2018-2023 Yukari Hafner, SIL Open
  Font License 1.1
  ([third_party/fonts/promptfont/OFL.txt](third_party/fonts/promptfont/OFL.txt)).
  It is compiled into the executable.
- [stb_image](https://github.com/nothings/stb) v2.34 for JPEG and PNG mod previews (public domain or MIT).
  Linux uses system [libcurl](https://curl.se/libcurl/) for GameBanana HTTPS requests.
- [stb_truetype](https://github.com/nothings/stb) v1.26 by Sean Barrett,
  public domain (or MIT), rasterises these fonts.
- [dr_mp3, dr_flac and dr_wav](https://github.com/mackron/dr_libs) by David
  Reid, public domain (or MIT-0), and [stb_vorbis](https://github.com/nothings/stb)
  v1.24 by Sean Barrett, public domain (or MIT), decode your own music and mods'
  ([third_party/dr_libs](third_party/dr_libs), [third_party/stb](third_party/stb)).
- [xxHash](https://github.com/Cyan4973/xxHash) v0.8.3 by Yann Collet, BSD
  2-Clause License, names the disc's textures as PCSX2 does, for PCSX2 texture
  packs ([third_party/xxhash](third_party/xxhash)).
- [SDL 3](https://libsdl.org) and [zlib](https://zlib.net), zlib License,
  fetched at build time (Windows builds ship `SDL3.dll`).
- [libchdr](https://github.com/rtissera/libchdr) v0.3.0, BSD 3-Clause, reads
  `.chd` disc images; it vendors the LZMA SDK (public domain), miniz (MIT) and
  zstd (BSD 3-Clause). Fetched at build time. Its notices and theirs are in
  [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md), which the Windows, macOS and Linux packages ship.
- The [Khronos](https://github.com/KhronosGroup/OpenGL-Registry) OpenGL ES 3.0
  headers (`third_party/khronos`), MIT and Apache 2.0, for the OpenGL ES renderer.
- The [Khronos OpenXR loader](https://github.com/KhronosGroup/OpenXR-SDK),
  Apache 2.0, in the PC VR package with its license (`LICENSE-OpenXR.txt`).
- [ANGLE](https://chromium.googlesource.com/angle/angle), BSD 3-Clause, built
  with vcpkg: Windows packages ship `libEGL.dll` and `libGLESv2.dll` with its
  license (`LICENSE-ANGLE.txt`).
