# GameBanana integration

For players and mod authors see [GameBanana mods](../MODDING.md#gamebanana-mods).
GT3R owns the browser, client, archive checks and receipt format. Each title
passes its own app identity and active data directory. The game numbers are
[26834 for GT3R](https://gamebanana.com/games/26834),
[26837 for GT4R](https://gamebanana.com/games/26837) and
[26838 for TTR](https://gamebanana.com/games/26838). TT patches the GT4 app
identity when staging its UI. Update GT3 first, then the GT4 engine link and
finally both TT links. If TT uses an older GT4 base, port the GT4 integration
to the pinned base before applying TT's existing patches.

After an install, apply the worker's discovery result to the game before
showing Mod settings. Resolve controls by receipt folder and disc
compatibility. Before switching, recheck the receipt and payload on a worker.
Only the menu thread calls the game's usual `set_mod_enabled`. Mirror its
per-disc setting in the session config so later installs and the exit scan
keep the choice. Toggling and editing settings require no GameBanana request.

## Shared mod settings

The regular Mods screens and the browser use `app/mod_settings_editor`.
It owns field input, the keyboard, draft, worker lifetime and the return to
the calling screen. Each game supplies the same callbacks for disc status
and applying the worker's scan. The selected folder ID preserves focus even
when priority changes the display order.

The regular menu opens the selected VFS folder directly. It never creates a
GameBanana receipt. The browser supplies a storage adapter that also verifies
the receipt and payload before reading and saving. Both use `vfs/mod_settings`
to read priority and shader parameters and preserve all other manifest bytes.
The writer rejects linked folders and files, checks for concurrent changes and
stages a replacement in a temporary subdirectory on the same filesystem.
Cancel discards the draft.

Keep minus and plus in the two rightmost slots of each numeric row. L2 or the
setting keyboard's Default key copies just that field's default into the draft.
A gold value and dot mark a numeric difference from the default, including
saved overrides. Compare at the game's precision so 1 and 1.0 match. Square resets
priority (zero if absent) and all numeric shader parameters. Status is a
per-disc preference and stays unchanged. The active
profile keeps one small INI file per edited or downloaded folder under
`mod-defaults/`. Its filename hashes the folder ID. Only a matching SHA-256
digest of the exact installed manifest allows the editor to use the recorded
values. Missing or stale records fall back to the current values. Settings saves
and GT4R/TTR reordering retain the baseline. For an in-game update, read the
package values before merging overrides and bind them to the resulting file.
Stage and roll back the defaults with the installation. No launcher metadata
or GameBanana requests are involved in a reset.

## Requests and lifetime

Only opening Browse Mods starts a catalog request. Each open creates a new
session and a worker reads the public [GameBanana API](https://api.gamebanana.com/).
The v11 Mod Index uses Generic_Game and Generic_MostDownloaded. Up to 20 pages
of 50 records are checked for game ID, visibility and content ratings. The game-scoped
`Util/ModCategory/NestedStructure` endpoint provides the category tree on open
and refresh, including empty categories. Match the numeric category IDs on
listings to this tree and count visible mods under each ancestor. A failed
category request falls back to the index. Category filtering, author/title search and sorting by added/modified date use that title's index.
Search terms stay local. Results display eight at a time. A larger catalog
requires a pagination change before the 1,000-record safety limit is reached.

The client checks the game and submission again in ProfilePage before presenting
files or following a download. Updates supplies the latest release notes when
available. Check for updates explicitly refreshes profiles for recorded
submissions in the current catalog and compares file IDs and upload dates.
Variants can have different upload dates, so the player always chooses a file.
The single-session response cache holds at most 24 entries of up to 2 MiB
each for five minutes. A 429 pauses requests for one minute. Local management
doesn't use this client. The game neither receives account credentials nor
shares its installed mod list with a separate service.

Images come from the GameBanana screenshot host. A file must have completed
analysis and a clean virus scan. The client constructs the numeric download
URL itself and accepts only HTTPS redirects to mod files on the distribution
host or numbered file caches. Never enable automatic redirects in a transport.
Profile and image bodies are bounded. Archives stream into a private staging
directory with the original sanitized basename. The existing mod importer
plans and extracts there before the confirmation screen. No remote markup is
rendered. Native plug-ins, executable payloads and unsafe archives are rejected.

## Ownership and verification

The profile stores receipts under gamebanana/GAME/SUBMISSION.json, outside
the installed content. A folder name is the VFS key. A submission title,
manifest name or sanitized launcher folder can signal a conflict. None grants
ownership. The installer compares content hashes, checks settings, repeats the
disk checks on confirmation and holds backups until the receipt is committed.
Cancellation is available up to the final rename transaction. A process or
power failure during the renames can require manual recovery. Keep directories
containing old-* backups under gamebanana-downloads-GAME in the profile cache.

RecompLauncher uses its [folder loader](https://github.com/elripalda/RecompLauncher/blob/main/src-tauri/src/mods.rs)
and [GameBanana integration](https://github.com/elripalda/RecompLauncher/blob/main/src-tauri/src/gamebanana.rs).
See its [developer guide](https://github.com/elripalda/RecompLauncher/blob/main/docs/DEVELOPERS.md)
and [support instructions](https://github.com/elripalda/RecompLauncher/blob/main/docs/ADD-SUPPORT.md).
The game never edits launcher-private install history. Resolving duplicates
created when the launcher installs second requires launcher cooperation.

Run the deterministic suite with `build/gt3r_tests gamebanana`. Its injected
transport, temporary profiles and software renderer need no live endpoint or disc.
For the launcher checks install `jsonschema==4.25.1` in a Python environment and
run `python tools/check_launcher.py GT3 --package PATH` from the game root.
For GT4 and TT use `engine/gt3r/tools/check_launcher.py` and the corresponding
game argument. Configure TT first to generate its identity header. Supply the
staged desktop folder or TT's dist directory. The checker verifies the upstream
schema revision and digest. Pass `--schema PATH` to use an offline copy.
