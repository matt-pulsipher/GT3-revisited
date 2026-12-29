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
to edit priority, shader parameters and declared options while preserving other manifest bytes.
The writer rejects linked folders and files, checks for concurrent changes and
stages a replacement in a temporary subdirectory on the same filesystem.
Cancel discards the draft.

The reset dialog opens on Cancel. Only an explicit Reset all selection
changes the draft. Start cannot bypass the question. The editor still needs
Save changes, and status remains a separate per-disc preference.

See [author-defined settings](../MODDING.md#author-defined-settings) for the
manifest format. `mod_options` validates defaults and current values for the
editor, updater and discovery. Native loaders can read the validated strings
in the selected `ModInfo::settings` map. VFS filtering compares paths already
discovered in that mod against `[settings.requires]`. The rules never open
files, evaluate expressions or grant script access. Shader bindings share the
existing parameter budget. The overlay host builds a fresh Lua table from
the same validated options. The shared editor keeps script access separate
from resettable fields. Only the host can approve the displayed digest for
the current folder and disc. A changed script or permission set needs new
approval. Test with `gt3r_tests gamebanana mod_settings mod_shader overlay`.

For author-defined options, only a section's `value` is mutable. The receipt
fingerprint protects its schema, defaults, rules and bindings. Check the new
declarations before preserving a nondefault value by ID. A removed setting,
different type or invalid selection blocks replacement. Unmodified settings
take the incoming defaults.

Priority and legacy shader values have no separate factory default. The profile
stores their initial values in `mod-defaults/` under a hash of the folder ID,
bound to the exact installed manifest digest. Existing or externally replaced
files supply their own baseline. For updates, capture package defaults before
merging player values and commit or roll them back with the installation.
Resetting does not contact GameBanana or edit launcher records.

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
