# Releasing

The CI on `master` builds every platform; a version tag's run drafts the GitHub
Release. A release needs the project's relay (online play and the update check read
its versions file) and the Android release key in the repository's secrets
(`ANDROID_KEYSTORE_BASE64`, `ANDROID_KEYSTORE_PASSWORD`); without the key the run
builds no APKs. `<relay host>` below is the relay's SSH target.

## Checklist

1. **Version.** Bump `project(GT3Revisited VERSION x.y.z)` in `CMakeLists.txt`
   (the game, the macOS bundle and Android's versionName / versionCode read it).
   The minor version goes up only when online play between the old and the new
   game breaks (physics, race rules, net messages); otherwise the patch version.
2. **Verify locally.** Build and test on macOS, Windows and Linux; for anything
   touching Android, a real device. Which tests: [TESTING.md](TESTING.md).
3. **Merge** everything for the release into `master`; the tree must be clean.
   Fixes go to `master` first.
4. **Notes.** Write the version's notes in [docs/RELEASE_NOTES.md](../RELEASE_NOTES.md), under the
   heading `# GT3 Revisited x.y.z` (newest first); the draft release takes that section
   (`tools/release/release-notes.sh vx.y.z` prints it).
5. **Commit and tag** the version on `master` (`git tag vx.y.z`), push the commit and the tag. The
   tag's `checked` job requires Linux, Windows and Android on the same commit. The unsigned
   iOS build is advisory. Once the tag's Mac package job succeeds, a queued or running macOS
   test can finish separately. Before publishing, confirm local Mac tests passed on the tagged
   revision and check for any late failures. If a required check fails or is cancelled,
   re-run the failed jobs of the run named by `checked`
   (`gh run rerun <id> --failed`), then re-run `checked`. The only exception is
   [a confirmed Mac runner shortage](#mac-runner-shortages).
6. **Relay first, if needed.** If the relay or rendezvous protocol changed, run
   `tools/gt3r-relay/deploy.sh <relay host>`. This keeps the versions file.
   If the new protocol rejects older clients, coordinate deployment with publication
   so players can download the update immediately. If the relay's
   `stats:` line changed, check the patterns in `tools/relay-monitoring/relay-health.py`
   and re-run its `install.sh` ([relay monitoring](../../tools/relay-monitoring/README.md)).
7. **Publish.** The tag's CI run drafts the GitHub Release (packages,
   one stable-named file per platform, `SHA256SUMS`, attestations). Check that every expected
   asset is there (`gt3r-windows-x64.zip`, `gt3r-windows-x64-vr.zip`,
   `gt3r-macos-arm64.zip`, `gt3r-linux-x86_64.tar.gz`, `gt3r-x86_64.AppImage`, `gt3r-linux-arm64-vr.AppImage`, `gt3r-android.apk`,
   `gt3r-quest.apk`; no APKs without the Android key), check the notes (GitHub's generated ones,
   with a warning in the run, when RELEASE_NOTES.md has no section for the version), check that the draft's tag is `vx.y.z`, publish.
   `.github/workflows/discord.yml` then mentions `@everyone` on the project's Discord with the notes'
   opening paragraphs (secret `DISCORD_WEBHOOK_URL`). **Actions → discord → Run workflow** previews
   a published release's message without posting it.
8. **Announce on the relay.** Once the downloads are live, run
   `tools/gt3r-relay/set-versions.sh <relay host> x.y.z` for GT3. For a coordinated
   release, announce each game separately with its own version. Put `--game gt4r`
   or `--game ttr` before the host for GT4 or TT.

   The relay already keeps different major and minor versions in separate lobbies.
   The script preserves each game's existing `min_online` and download URL. Raise
   the minimum explicitly if a protocol change requires older players to update.
   When adding a game for the first time, supply both the minimum and the release
   URL after the version. See [Versions and updates](ONLINE.md#versions-and-updates).
9. **Check.** A build of the new version with `GT3R_UPDATE_CHECK=1` and an
   isolated data folder (`portable.ini`) logs "Update check: this is x.y.z;
   latest x.y.z"; an older build shows the update dialog.

## Package provenance

Each public version tag attests the desktop files and both signed APKs in their own build jobs
before upload. The release job also attests the final downloads under their stable names and
writes `SHA256SUMS`. To verify an individual package against its tag, run
`gh attestation verify <file> --repo <owner>/<repository> --source-ref refs/tags/vX.Y.Z`.

## Mac runner shortages

On a version tag, `checked` can defer the macOS check, and `release` can draft without
`gt3r-macos-arm64.zip`, only for jobs GitHub explicitly reports it could not assign because of
macOS capacity. Each deferred job must have no runner and no steps. A queued package still waits.
The pending test rule above requires a successful Mac package and does not defer the ZIP.
Ordinary cancellations, build or test failures and missing files from successful jobs block
the release. Nightlies still require every package job.

1. Check the warnings in `checked` and `release`. A cancelled Mac package can leave the tag run
   red even when `release` succeeded. Review the draft as usual. If publishing before the Mac ZIP
   arrives, mention that in the notes. The Mac update link returns 404 until the upload, so
   consider waiting to announce the update on the relay.
2. In the **original tag run**, re-run just **package (macos-15, macos-arm64)**. This also re-runs
   `release`. Use the same run so the other packages are reused. The Mac ZIP is built and attested
   on GitHub from the same tag, then added to the draft or published release. The workflow checks
   existing package digests and updates `SHA256SUMS`. It leaves other downloads and release notes
   alone. If the manifest upload fails, re-run `release` alone. Remove any temporary note once
   the ZIP is available.
3. Re-run a deferred macOS check on the original commit's build run.

For local tests of the decision and upload logic run `python3 tools/release/test_tag_release.py`.

## Nightly builds

Every day the CI (`.github/workflows/build.yml`, jobs `nightly` and `nightly-release`)
packages `master` for testers, as the prerelease **nightly**
(`https://github.com/<owner>/<repo>/releases/tag/nightly`). Nothing to do by hand;
**Actions → build → Run workflow** with *nightly* makes one at once.

- **When.** Scheduled starts at 08:17, 09:47 and 11:17 UTC, because GitHub starts scheduled
  runs late, or skips them, when it is busy. The first that runs makes the day's nightly
  (about 15 minutes); the later ones do nothing, unless it failed, when they try again. A run
  still going after 75 minutes is stuck: the next start cancels it and builds instead. The
  package jobs stop after 60 minutes.
- **Which commit.** `master`'s newest commit when the run starts, whether or not its push
  run has passed (the nightly run builds packages only; its tests run in the push run). A
  nightly is made whenever something merged since the last one; a day when the nightly
  already holds that commit builds nothing.
- **Failures.** A failed nightly opens the issue "Nightly build failed" (or comments on it);
  the next nightly made closes it.
- **Version.** `CMakeLists.txt`'s x.y.z, with the patch one higher once `vx.y.z` is tagged,
  plus `-nightly.YYYYMMDD`: after 0.9.2 is released, 0.9.3-nightly.20261201
  (`tools/release/nightly-version.sh` gives it to CMake and Gradle; the checkout stays as it is). The
  game, the window, the log and Android's versionName show it. Android's versionCode is
  that x.y.z's, so a nightly APK installs over the release before it, and the release
  that matches its x.y.z installs over it.
- **Files.** The packages under the releases' stable names, `SHA256SUMS` and attestations,
  replaced only when every package job passed (one failure keeps the previous nightly
  whole). The release is made again each night (same tag, same links), so its date is
  the build's. The nightly, like every release package, builds on GitHub's runners.
  The tag `nightly` moves to the nightly's commit. Direct links:
  `.../releases/download/nightly/<name>`. The notes list the commits since the newest
  release.
- **Updates.** A prerelease is never `.../releases/latest`, and the relay's versions file
  names releases only, so released games are never told about a nightly. A nightly is
  told about the release that passes its x.y.z, by the usual check: x.y.z-nightly counts
  as older than x.y.z (docs/dev/ONLINE.md "Versions and updates"). It is not told about
  newer nightlies.
- **Online.** The relay sees x.y.z: a nightly plays with every game of its x.y, releases
  and nightlies alike, and min_online applies to it as to a release. A change that breaks
  online play between versions is the next x.y: bump the minor version in `CMakeLists.txt`
  when it is merged, so nightlies carrying it race only one another.
