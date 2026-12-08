# GT3 Revisited 0.9.5

GT3 Revisited 0.9.5 adds Simulation mode settings for GT Mode races, lets mods add courses, and brings a Discord Join button for online battles.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- Settings: Simulation mode for GT Mode races: race length, tire wear, opponent count and catch-up (#649, thanks @19WAS85)
- Mods: mods can add courses, raced in custom races and the Event creator (#651, thanks @sxdot)
- Mods: a mod car with its own body places its own lamp glows (`[lamps]`)
- Mods: the course converter turns a .glb back into a course file
- Online: Discord shows a Join button and invites for online battles, with an option to show the join code
- Online: `--host` and `--join <code>` start the game in an online session
- Camera creator: a Roof anchor that fits every car
- Touch controls: a ghost button (thanks @gtpdz)

## Fixes

- Controllers: triggers on gas and brake respond from the first 2 % of travel, not 12 %
- Car reflections: tail lamps under clear covers (Altezza RS200 and others) shine as in the original
- Touch controls: moving a corner block next to a control no longer freezes the game

## Online

0.9.5 plays online with 0.9.0 to 0.9.4. Players join hosts on their own version line (0.9.x with 0.9.x).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-linux-x86_64.tar.gz` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

# GT3 Revisited 0.9.4

GT3 Revisited 0.9.4 adds mouse steering on computers, sells a car's stock wheels at the wheel shop, and installs PCSX2 texture packs straight from their .zip files.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- Controls: Mouse steering on computers, with an optional mouse throttle and brake (#625, thanks @Alejandro-Suarez-Rincon)
- PAL: the Opel and Vauxhall dealers in every European language (#633)
- Car database: put a car's stock wheels on sale at the wheel shop
- Mods: a .zip of PCSX2's texture folders installs as texture packs (#616, thanks @sxdot)
- Mods: exported disc rims load back as mod wheel rims
- Memory cards: 16, 32 and 64 MB card images are read

## Fixes

- Normal-car events accept stock cars on sports or racing tires (#620, thanks @apex-late)
- Arcade races: the HUD's back panels are no longer black after the menus (#636)
- License FAIL screen: the darkened picture of the original (#599)
- Arcade car page: the whole page blurs behind the step buttons, as in the original (thanks @apex-late)
- Touch controls: the camera button no longer pauses the race when tapped near its edge
- Scenery beside the camera no longer flashes white
- Started from a launcher, the game uses the launcher's data folder and leaves updates to it

## Online

0.9.4 plays online with 0.9.0 to 0.9.3. Players join hosts on their own version line (0.9.x with 0.9.x).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-linux-x86_64.tar.gz` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

First launch on each platform: [Installing](https://github.com/matt-pulsipher/GT3-revisited#installing).

Verify downloads with `SHA256SUMS` or `gh attestation verify <file> --repo matt-pulsipher/GT3-revisited`.

GT3 Revisited is MIT-licensed. *Gran Turismo* is a trademark of Sony Interactive Entertainment; this project is not affiliated with or endorsed by Sony or Polyphony Digital.

**Full Changelog**: https://github.com/matt-pulsipher/GT3-revisited/compare/v0.9.3...v0.9.4

# GT3 Revisited 0.9.3

GT3 Revisited 0.9.3 adds video export to replays, default driving aids for new cars, and loads PCSX2 texture packs directly.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- Replays: Video export to MP4 or PNG frames, with sound, motion blur and a choice of size and shutter angle (#570, #578, thanks @gtpdz)
- Replays: Film 448p / 720p picture, a live pre-rendered-movie look with motion blur and depth of field (#589, #600, thanks @gtpdz)
- Settings: a General tab first, with default ASM and TCS for newly bought cars (#252)
- Mods: PCSX2 texture packs load from their own folder, with no conversion or dump needed (#605, #608, thanks @sxdot)
- DualSense: the throttle trigger's buzz holds steady at the edge of grip, with its own Throttle buzz setting

## Performance

- Races load sooner: the menus build the chosen course ahead (thanks @takamorita)
- Races and menus: fewer full-screen copies per frame (#601, #602, thanks @takamorita)
- Menus: the next page's layouts decode during the fade (thanks @takamorita)

## Fixes

- Ghost cars look like the original's (#591, thanks @gtpdz)
- Car reflections: no more flicker on Adreno GPUs with MSAA, and even reflections across windshields like the Zonda's (#590, #607, thanks @gtpdz)
- Textures: fewer seams at picture edges (#594, thanks @gtpdz)
- Opponents in mod cars sit on the mod car's own wheels (#542)
- Quick race: mod events keep their own grid order and your place (#569)
- Concept: Game Status shows prize cars and presents as given (#571)
- In-car view: the speedometer needle passes over the odometer, as in the original
- The day counter stays in place when a popup opens (#604)
- Menus and race exits end their fades on a black frame (thanks @takamorita)
- A stray Cross press in the menus no longer steps the frame back (thanks @apex-late)

## Online

0.9.3 plays online with 0.9.0, 0.9.1 and 0.9.2. Players join hosts on their own version line (0.9.x with 0.9.x).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-linux-x86_64.tar.gz` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

First launch on each platform: [Installing](https://github.com/matt-pulsipher/GT3-revisited#installing).

Verify downloads with `SHA256SUMS` or `gh attestation verify <file> --repo matt-pulsipher/GT3-revisited`.

GT3 Revisited is MIT-licensed. *Gran Turismo* is a trademark of Sony Interactive Entertainment; this project is not affiliated with or endorsed by Sony or Polyphony Digital.

**Full Changelog**: https://github.com/matt-pulsipher/GT3-revisited/compare/v0.9.2...v0.9.3

# GT3 Revisited 0.9.2

GT3 Revisited 0.9.2 adds a photo mode to replays and a new online lobby, and loads races faster again.

As always, you need a disc image (`.iso` or `.chd`) made from your own copy of *Gran Turismo 3 A-Spec*, or of a *Gran Turismo Concept* release for Concept support.

## New

- Replays: Photo mode, with a free camera, motion blur, depth of field and PNG saving (#467, thanks @gtpdz)
- Online lobby: redesigned around the grid, race rules, your car and the session (#540, thanks @sxdot)
- Event creator: Catch-up, Grid order and Your place for each race

## Performance

- Races load faster: each car and course part is read and built only once (#455, thanks @takamorita)
- Races: fewer slow frames, as the music position no longer waits for the audio mix (thanks @takamorita)
- Windows: builds compile in parallel

## Fixes

- Race sound: a fitted muffler or turbo kit changes the exhaust note, for player 2 and opponents too (#541)
- Textures no longer show streaks from the picture beside them (the Alto Works' roof stripes)
- Mods: .zip files with names that aren't UTF-8 install, and a failed install no longer closes the game

## Online

0.9.2 plays online with 0.9.0 and 0.9.1. Players join hosts on their own version line (0.9.x with 0.9.x).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `gt3r-windows-x64.zip` |
| Windows PC VR (Quest Link, SteamVR) | `gt3r-windows-x64-vr.zip` |
| macOS (Apple Silicon, macOS 12+) | `gt3r-macos-arm64.zip` |
| Linux (x86_64, Vulkan or OpenGL ES) | `gt3r-linux-x86_64.tar.gz` |
| Android (7.0+) | `gt3r-android.apk` |
| Meta Quest | `gt3r-quest.apk` |

First launch on each platform: [Installing](https://github.com/matt-pulsipher/GT3-revisited#installing).

Verify downloads with `SHA256SUMS` or `gh attestation verify <file> --repo matt-pulsipher/GT3-revisited`.

GT3 Revisited is MIT-licensed. *Gran Turismo* is a trademark of Sony Interactive Entertainment; this project is not affiliated with or endorsed by Sony or Polyphony Digital.

**Full Changelog**: https://github.com/matt-pulsipher/GT3-revisited/compare/v0.9.1...v0.9.2
