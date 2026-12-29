# Which tests to run

What to run for a change, and about how long it takes on the development Mac. The rules for contributors are in
[CONTRIBUTING.md](../../CONTRIBUTING.md#tests); the harness is [DIFF_HARNESS.md](DIFF_HARNESS.md).

For achievement changes, see the [Casual Mode tests and session checks](RETROACHIEVEMENTS.md#verification).

## Tiers

Run the tier that matches your change before merging. The whole suite runs on no disc and US 1.10 only;
the other discs run the changed area's tests, picked by a name filter, not whole suites:

| Change | Run | Time |
|---|---|---|
| Every change | the whole unit suite with no disc and with US 1.10; the program-code check (`tools/check_program_code.py`) | with `-j auto`, about 15 s with no disc and 5 min with US 1.10 (most of it one test, `gltf_course_round_trip_disc`; 13 min in one process); the check seconds |
| Beyond that, the changed area | its tests (a `gt3r_tests` name filter) on PAL and NTSC-J, and on a Concept disc where the area applies (opening discs, the program locator, the menu flow: `GT3R_DISC_CONCEPT=... gt3r_tests concept_disc`) | seconds to a minute |
| Physics or race code (`sim/`, the race flow, collisions, the AI) | also the diff harness on US 1.10, and `race_tick_exact` on PAL and NTSC-J | about 20 min for the US harness (`race_tick_exact` about 11) |

The filter is a substring of the test names (`ok` / `FAIL` lines; `gt3r_tests --list` lists them), and a run takes
several (a test runs when its name holds any of them). A change
to the GT Mode dealer menu, for example, runs on the other discs as (`$PAL`, `$JP`: see Commands):

```bash
GT3R_DISC="$PAL" ./build/gt3r_tests gtmode_menu_disc_dealer
GT3R_DISC="$JP" ./build/gt3r_tests gtmode_menu_disc_dealer
```

A test that only reads NTSC-U data (`test::test_disc()`) skips on PAL and NTSC-J ("skip ... needs GT3R_DISC"); the
ones that work on every region use `test::any_region_disc()`. If the area's tests all skip there, the change needs
a test that runs on every disc.

Playtest builds are built right away from the branch, with the two unit suites of "every change" (about 2 min) beside
the build. Nothing else holds them up.

The full matrix runs before a release, or in the background; it never blocks a merge or a playtest
build. It is the unit tests with no disc, US 1.10, PAL and NTSC-J (US 1.00: `disc_identity` only), with
`GT3R_DISC_CONCEPT` set (`program_locate_other_builds`, and every `concept_disc` test: its data, languages and the
front end's flow), the whole harness on US 1.10 with `GT3R_CARHIT_SWEEP=1`,
`race_tick_exact` on PAL and NTSC-J, `race_start_exact` with `GT3R_START_EVENTS=all`, and the platform hashes on
x86-64 as well as arm64 (the no-disc unit suite on both; the `*_platform_hash` tests pin the values).

US 1.00 (`SCUS-97102`): only `GT3R_DISC=<US 1.00> gt3r_tests disc_identity` (it opens as the NTSC-U release), in the
full matrix. Its CORE.GT3 and GT3.VOL are byte-identical to US 1.10's, so every other test repeats the 1.10 run.

One-off, in no tier: when disc support changes or another NTSC-U printing turns up, compare the two US discs byte for
byte, `GT3R_DISC=<US 1.00> GT3R_DISC_IDENTITY=<US 1.10> gt3r_tests disc_identity` (CORE.GT3 and every GT3.VOL file as
stored; about 3 s). Nothing else sets `GT3R_DISC_IDENTITY`.

## Sharing a machine

On macOS and Linux, use Python 3 to share one worker pool across local builds
and test runs, even in separate clones. Run the helper from the checkout
you are working in. It also works with the copy in a pinned engine.

```sh
python3 tools/with_jobs.py cmake --build build --target gt3r_tests -j @jobs
python3 tools/with_jobs.py build/gt3r_tests -j @jobs
GT3R_DISC="$US" python3 tools/with_jobs.py build/gt3r_tests -j @jobs
```

The helper replaces the argument `@jobs` with the number of available slots,
waiting if all are busy. It holds them until the command exits. Add
`--max-jobs 4` before the command to leave room for other work. A serial
command without `@jobs` takes one slot. Use the placeholder for parallel
commands, since the helper does not rewrite explicit job counts or limit
internal threads. Wrap the build and the test separately.

The default is one fewer than the available processors, capped at one
worker per 2 GiB of physical RAM where available, with a minimum of one.
This is a scheduling estimate. Set the same positive `REVISITED_JOBS` in
all participating shells to choose a different total, for example in a
memory-limited container. Only wrapped commands participate. They use
advisory file locks under `~/.cache/revisited/jobs/` per host. Leave those
files in place, even when empty. Each checkout still needs its own build
directory. The test selection, sharding and CI commands are unchanged.

## Commands

```bash
D=<folder with the disc images>
US="$D/gt3-us-1.10.iso"; US100="$D/gt3-us-1.00.iso"
PAL="$D/gt3-pal.iso"; JP="$D/gt3-ntsc-j.iso"

# Whole unit suites (every change: the first two; the full matrix: all four), each in parallel (-j auto: a process per
# processor); each ends with "N failure(s), M skipped"
./build/gt3r_tests -j auto > none.log
GT3R_DISC="$US" ./build/gt3r_tests -j auto > us.log
GT3R_DISC="$PAL" ./build/gt3r_tests -j auto > pal.log
GT3R_DISC="$JP" ./build/gt3r_tests -j auto > jp.log
tail -n 1 none.log us.log pal.log jp.log

# US 1.00: it opens as the NTSC-U release (the byte comparison with 1.10 is the one-off above)
GT3R_DISC="$US100" ./build/gt3r_tests disc_identity

# The program's instruction words stay out of the repository: any file with three or more of a routine's words
# close together fails (keep hashes of masked code instead, src/sim/exact/program_locate.h); exit 3 = findings
python3 -I tools/check_program_code.py . "$US" "$PAL" "$JP"

# Diff harness (any build directory with GT3R_BUILD_DIFFHARNESS, the default on desktop)
./build/gt3r_diffharness "$US"
./build/gt3r_diffharness "$PAL" race_tick_exact
./build/gt3r_diffharness "$JP" race_tick_exact
GT3R_CARHIT_SWEEP=1 ./build/gt3r_diffharness "$US"                       # full matrix
GT3R_START_EVENTS=all ./build/gt3r_diffharness "$US" race_start_exact    # full matrix

# Full matrix: the Concept discs, separated by ';'
GT3R_DISC_CONCEPT="$D/concept-2001-tokyo.iso;..." ./build/gt3r_tests program_locate_other_builds
# The Concept discs' own data (database, game config, course files): run it when the car database or disc/region changes
GT3R_DISC_CONCEPT="..." ./build/gt3r_tests concept_disc_data
# Concept's front end: each release's languages and language page (concept_disc_languages), and its menus walked from
# the title to a race request and back (concept_disc_flow); run them when menu/flow or game/concept_* changes. The
# rules alone (concept_state_*, concept_release_languages) need no disc.
GT3R_DISC_CONCEPT="..." ./build/gt3r_tests concept_disc
```

x86-64 for the platform hashes: an x86-64 build on the Mac, run under Rosetta (`cmake -S . -B build-x86
-DCMAKE_OSX_ARCHITECTURES=x86_64 -DGT3R_FETCH_SDL=ON -DFETCHCONTENT_SOURCE_DIR_SDL3=<an SDL source tree, e.g. a
build's _deps/sdl3-src>`, then `./build-x86/gt3r_tests`); or an `ubuntu:24.04` container with `--platform linux/amd64`
and the CI's packages ([PLATFORMS.md](PLATFORMS.md)), or the Windows build PC.

## Scripted runs

A scripted run runs without a window on the desktop (`platform/windowless.h`), so it can go while someone works at
the machine: `--shot`, or any of `GT3R_POINTER_SCRIPT`, `GT3R_GT3MENU_SCRIPT`, `GT3R_GT3MENU_OPEN`,
`GT3R_GTSETTING_SCRIPT`, `GT3R_GTMODE_FAKE_RACE`, `GT3R_RACE`, `GT3R_QUICKRACE`, `GT3R_ONLINE`, `GT3R_MENU`,
`GT3R_VIEWER`, `GT3R_MOD_ZIP`, `GT3R_PCSX2_PACK` or `GT3R_SAVE_TEXTURES` set. It shows no window and no Dock icon,
takes no focus, plays no sound (SDL's dummy audio driver, unless `SDL_AUDIO_DRIVER` is set) and reads none of the
player's keyboard, mouse, touch, pens or controllers (they are never opened), clipboard, dropped files or window
focus. It opens no file dialog (answered as cancelled; `GT3R_FILE_DIALOG` still answers them), browser, folder or
message box, and leaves Discord and the update server alone (`GT3R_DISCORD=1`, `GT3R_UPDATE_CHECK=1`). Each frame
is drawn as with a window and read back instead of presented, so the pictures are the same.
On Vulkan the game then submits an empty command buffer requesting the hidden window's swapchain.
This lets SDL release unused transfer memory without showing a frame. When updating SDL, check a long
windowless race on Linux with Vulkan. On AMD the process's `drm-memory-gtt` in `/proc/<pid>/fdinfo/`
should settle after loading instead of growing with each frame.

- `--visible` (or `GT3R_VISIBLE=1`) shows the window; `--headless` (or `GT3R_HEADLESS=1`) hides any run. The
  command line comes before the environment. Phones, tablets and VR builds always show theirs.
- `--pace <n>|display|off`: a windowless run draws 60 frames a second by default (a `--shot` frame is 1/60 s of
  game time, so movies, music and the network keep real time); `off` as fast as the machine draws (long `--shot`
  runs), `display` at the display's refresh rate.
- With `--shot`, what follows the clock in the pictures follows the frames instead: car fades, showroom and prize
  models, the loading fade, and the clock-value seeds (replay cameras, GT Mode's random state, song order). Frame N
  is then the same picture on every run, with a window or without. Movies follow the real clock and may land a
  frame either way.
- `GT3R_HITCH`'s `present` column is the wait for the GPU in a windowless run.
- `GT3R_PROFILE=1` logs the hierarchical frame profiler's update/render/present report when the
  run exits. `Render` is the whole CPU-side frame-composition interval: screen composition,
  overlays, screenshot/readback work and gamma completion, but not GPU execution, presentation
  or pacing/sleep. It is a coarse attribution anchor, not a low-level renderer breakdown.
- A run ends as it always has (`--shot`, `quit=`), or with SIGTERM / Ctrl+C.

### Slow frames

GT3 and GT Concept automatically log a warning when the game thread spends over 250 ms before
presentation. The phase times add up to the work for that frame. The race details break out the
simulation steps, controller feedback, sound, scene setup (including reflections) and drawing
within those phases. Drawing measures game-thread time and can include driver waits.

Disc reads count only calls to the ISO or CHD reader on that thread, including any wait for
another reader and CHD decoding. A background music read alone adds nothing. Presentation and
long gaps between frames have separate warnings. For shorter stalls, set `GT3R_HITCH` to a
threshold in milliseconds to also log the interval from the previous frame's end.

## Running suites in parallel

Every `gt3r_tests` process writes only in its own folder, `$TMPDIR/gt3r-tests-<pid>-<random>/`
(`tests/test_framework.h`): the tests through `test::temp_path` / `test::temp_dir`, the code under test through
`TMPDIR` / `TMP` / `TEMP` and `GT3R_DATA_DIR` (its user data folder: saves, replays, mods), all pointed there as the
run starts. The folder is removed when the run ends; `GT3R_KEEP_TEST_TMP=1` keeps it and prints its path, and so does
a crash. Nothing goes to the working directory or the player's user data folder, so runs with different discs (and
ctest) can share one build directory and go at once. The harness only reads. Machine load slows every run: the times
above are with other runs going.


## Replay benchmarks

`gt3r <disc.iso> --benchmark <replay.gt3replay> --benchmark-out <file>` plays a
replay forward from frame zero through the normal race and rendering path,
windowless by default. `<replay.gt3replay>` is an explicit host path: benchmark mode never
falls back to a same-named replay in the replay library. One replay tick is
stepped for each rendered playback frame, so the measured work does not depend
on how fast the machine draws it. `--benchmark-warmup <n>` leaves the first n
playback frames out of the statistics (default 120). Unless `--pace` is given
the run is unpaced. A run that has not finished `--benchmark-timeout <seconds>` after its
first frame (default 1800; 0 for no limit) ends with an invalid result. The process exits
with status 0 for a valid result and nonzero otherwise; the result file is written either way.

Real keyboard, mouse, touch and controller input is filtered for the whole
benchmark, including a `--visible` benchmark: the visible mode is for observing
the run, not interacting with it. Scripted input events are filtered too, and
the `GT3R_RACE` debugging preset is ignored for benchmark playback; the replay
file alone drives the run. Replay-scrub keyframes are not captured in
benchmark mode. Independent launch/automation controls that could alter the
screen stack or quit early (`--shot`, `--screen`, `--browse`, `--host` and
`--join`) are rejected rather than producing a misleading measurement.
Windowless `present` time includes the one-pixel readback that waits for the
GPU.

By default the workload is canonical: `--benchmark-settings canonical` puts the
in-memory render and replay settings at fixed values before renderer setup,
and `--benchmark-music fixed` plays the lexicographically first race BGM file
(ordinarily `bgm/race_a01.ads`) from a one-song in-memory playlist. The same
song is kept even when `--benchmark-music off` makes replay BGM silent, because
its markers still time replay camera cuts. `inherit` deliberately uses the
profile's settings or music instead. Explicit launch arguments such as
`--msaa` and `--render-scale` remain deliberate overrides and are identified in
the result. Canonical mode ignores the render-shape-changing diagnostic escapes
`GT3R_NO_ENV`, `GT3R_ORIGINAL_RES` and `GT3R_DYN_CYCLE`; benchmark playback
always ignores the `GT3R_RACE` preset. Their active/ignored state is recorded,
as are measurement diagnostics such as `GT3R_PROFILE`, `GT3R_HITCH`,
`GT3R_RACE_TRACE` and `GT3R_EXACT_DEBUG`. Benchmark runs block writes to
`config.ini`, the race playlist, custom playlists and song metadata: measuring
must not mutate the profile. Benchmark output, runtime logs and shader/pipeline
caches are intentional non-profile artifacts.

The result is schema-versioned JSON written to a temporary file and renamed over
the output path. The replay needs its exact race recording. A result is valid
only when exact playback reaches the recording's final race state, the outer
input stream, consumed playback stream and exact race recording have the same
frame count, every rendered playback frame stepped exactly one replay tick,
and the observed input-lock and render-scale invariants held. Failures still
write a schema-versioned result with `valid:false`
and an error where the run reaches shutdown.

Version 1's `benchmark` object reports rendered playback frames (including
warmup), measured frames and measured simulation ticks after warmup, the pacing
mode, `elapsed_wall_ms` from the first measured frame's start to the final
measured frame's end, and the derived `mean_fps`. `pace` is the validated
windowless pacing selection; a `--visible` benchmark is windowed, so
`system.windowless` is false and normal windowed presentation/vsync apply
instead. The nested `timing` objects
report mean, nearest-rank p50/p95/p99, 1%-low, and over-budget counts for whole
frame, update, render and present times. Those distributions measure work inside
an app frame; inter-frame pacing sleep is not part of them. `elapsed_wall_ms`
does include the real spacing between measured frames, so unpaced and paced runs
can be compared without ambiguity. Counts and timestamps are JSON numbers; JSON
does not have a distinct integer type.

The `replay` object reports course/car labels, the outer input stream length,
the exact recording length, the consumed playback frame count, the tick rate,
whether playback matched at the recording end, and the recording's program/data
fingerprints plus expected and actual record-end final hashes as 16-digit
hexadecimal strings (the actual hash is omitted if playback never reaches the
recording end). `configuration` records the effective typed video snapshot,
replay options, music selection/observation, command-line override sources and
relevant diagnostic environment variables. `system` records the build version,
the build information ([PLATFORMS](PLATFORMS.md#build-information)), platform, windowless
state, renderer and runtime GPU facts. `disc` records the opened disc's serial,
version, video mode, region key, file digest and modified-release flag when a
disc is open. `mods` records the active mod count, per-mod identity/counts and
a deterministic structural manifest hash; it does not hash large content files.
Active mods are not disabled because exact replay content may depend on them,
but canonical results with different active mods are different workloads. The
v1 manifest is structural identity, not a full bit-for-bit content audit.

`tools/benchmark_validate.py --gt3r <build/gt3r> --disc <disc.iso> --replay <replay.gt3replay>` is the
repeatable disc-gated validation path. It runs a positive canonical benchmark,
repeats it to check fixed music and exact-state determinism, verifies that the
profile files did not change, and runs malformed, incompatible, frame-count and
final-state-corruption variants as negative cases. Use `--workdir <dir>` to keep
logs and results (each validation's in a new `results-*` folder there).
