# RetroAchievements

[Player setup](../../README.md#retroachievements) · [Port integration rules](https://docs.retroachievements.org/general/recomps-and-decomps) · [rcheevos](https://github.com/RetroAchievements/rcheevos)

GT3 Revisited, GT4 Revisited and TT Revisited use the same Casual Mode client.
The player signs in separately in each app. A game can still start and run
without an account or an internet connection.

## How a session works

1. The app calls `ra::Client::start` with its data directory and whether the
   run is interactive. Scripted captures, benchmarks and device tests skip
   login. Without a saved login, the app waits for the player to sign in.
2. At login, [the client](../../src/achievements/client.cpp) creates an
   `rc_client` and immediately disables Hardcore. Keep it disabled for the
   entire lifetime of the client. Leaderboard submissions are off.
3. The app passes the mounted image's sector reader and a title-specific
   initializer to `open_disc`. After sign-in, [the disc reader](../../src/achievements/disc_hash.cpp)
   computes the PS2 hash with `rc_hash`. The reader handles ISO and CHD images
   and the platform's file access. The hash comes from the original image
   before file overrides. The server identifies the game and supplies the
   definitions and the player's previous unlocks.
4. The title publishes its current state into [a sparse view of PS2 memory](../../src/achievements/memory.h).
   `rc_client_do_frame` reads that view and evaluates the server's conditions.
   The SDK tracks previous values, hit counts, challenge state, measured
   progress, awards and retries. The game's save and the player's achievement
   history remain separate.
5. During each app update, including pauses, `idle` handles completed HTTPS
   requests and runs the SDK's idle work. The network thread owns only a
   request and its response. Callbacks, memory reads and notifications run
   on the game thread.
6. Close the disc before replacing its reader. An outstanding award keeps
   the old SDK session alive through any retries. Evaluation stops immediately
   and the next image loads after synchronization. Deliver completion events
   before unloading, including on shutdown when there may be no next frame.

## Maintaining a title adapter

The initializer selects a layout from the mounted release. An unsupported
release supplies an empty initializer. Always let the server decide whether
the hash has a set. Keep game IDs, award IDs, thresholds and copies of the
set out of the integration.

| Game | Releases with a layout | Sources of state |
| --- | --- | --- |
| [Gran Turismo 3](https://retroachievements.org/game/2830/hashes) | US, Europe, Japan | [GT Mode and race data](../../src/game/gt3_achievements.cpp), [live field](../../src/app/screen_race_achievements.cpp), licence records and menu transitions |
| [Gran Turismo 4](https://retroachievements.org/game/20580/hashes) | US, Europe | SpecDB race and course IDs, settings sheets, simulation, results and championship payouts |
| [GT4 Spec II](https://retroachievements.org/game/30930/hashes) | Verified 1.10 | The Online Test layout, Spec II options, regulation file loads and pad state |
| [Tourist Trophy](https://retroachievements.org/game/24612/hashes) | US, Europe | Regional event and course IDs, riding settings, rider and bike data, School and series results |

The other adapters live in `src/gt4r/race/gt4_achievements.cpp` in
[GT4 Revisited](https://github.com/matt-pulsipher/GT4-revisited) and
`src/game/tt_achievements.cpp` in
[TT Revisited](https://github.com/matt-pulsipher/TT-revisited). Both projects
pin the shared engine. TT stages its app changes through `tools/app.patch`.

* Use the set author's PS2 code notes for addresses, offsets, widths and
  units. Publish all direct operands at initialization, including inactive
  region alternatives. The SDK validates addresses before the first tick.
  Leave unknown bytes unmapped. A read crossing an unmapped byte fails.
* All pointers in the view are 32-bit guest addresses. Pointer targets may
  live anywhere free within the view. Keep layout offsets and little-endian
  values consistent with the original game. A null pointer represents an
  absent object. Clear old slots when the next field is smaller.
* Publish grid, simulation and result transitions in order. Evaluate once
  per original game tick. Do not count a pause, a repeated render, a demo,
  a replay or an online spectator frame. A title may run several simulation
  ticks per displayed frame.
* Preserve hit counts between races. Call `reset_progress` across a change
  of save or career. A loaded save supplies current values, with no fabricated
  completion transitions. Each set determines whether past progress counts.
* If a set changes, check the current code notes and the live values of the
  affected fields. A successful load verifies the direct addresses. Indirect
  conditions also need gameplay tests.

## Account and network

The [account file](../../src/achievements/account.cpp) is opt-in and holds the
username and session token in plain text. Treat it as private. On desktop it
is `retroachievements.login` in the data directory. Android uses the app's
no-backup directory and iOS uses the app's preferences directory. Never
include it in a support archive, copy it between machines, or log request
or response bodies. Signing out removes the saved login. A temporary outage
keeps it available for a retry. An expired token requires signing in again.

Requests use HTTPS through WinHTTP, NSURLSession, Android's
HttpsURLConnection or libcurl. The SDK retries failed awards in the current
session. Keep the game open until pending unlocks sync. Closing the app or
signing out during an outage can lose unsent awards.

The client builds one User-Agent from the app identity, platform and SDK
version. For a new client name, send an example from a release build and
the project URL to RAdmin on RetroAchievements to clear the
[Unknown Emulator warning](https://docs.retroachievements.org/general/recomps-and-decomps#registering-your-user-agent).
Examples for macOS builds with rcheevos 12.5 follow.

```text
GT3Revisited/0.12.0 (macOS) rcheevos/12.5
GT4Revisited/0.5.0 (macOS) rcheevos/12.5
TTRevisited/0.2.0 (macOS) rcheevos/12.5
```

## Verification

Run [the normal suites](TESTING.md) and the focused tests below.
[The client tests](../../tests/test_achievements.cpp) use a synthetic PS2
image, a small test set and an in-process transport. They exercise the real
SDK, including a previous unlock, a multi-hit pointer condition, a pause,
save changes, an unsupported address, expired login, failed requests and a
disc switch during a retry. They require no account or external service.

```sh
python3 tools/with_jobs.py cmake --build build --target gt3r_tests -j @jobs
python3 tools/with_jobs.py build/gt3r_tests -j @jobs achievements
GT3R_DISC="$US" python3 tools/with_jobs.py build/gt3r_tests -j @jobs achievements
```

Repeat the last command with each supported image. The GT4 test filter is
also `achievements`. For TT use `tt_ride_test "$TTR_DISC" achievements`.
Use disposable profiles and a mock transport for automated input. Never
send test awards to a player's account.

For an interactive check, open RetroAchievements from the home menu,
verify the title and previous unlock count, then play a locked challenge.
Check the progress indicator, a single unlock and the updated list. Return
to the game, confirm that a replay earns nothing, then restart and verify
the same achievement is still unlocked. For a port-specific fix, include the test results
in the pull request for that game.
