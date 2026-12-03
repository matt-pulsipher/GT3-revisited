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
