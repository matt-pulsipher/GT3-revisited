"""Offline tests for tagged releases. Run with python3 tools/release/test_tag_release.py."""

import contextlib
import hashlib
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import release_gate as gate
import tag_release as release

# A release's packages (docs/dev/RELEASE.md), written out here rather than taken from tag_release.
MAC = "gt3r-macos-arm64.zip"
DESKTOP = {"gt3r-windows-x64.zip", "gt3r-windows-x64-vr.zip", "gt3r-linux-x86_64.tar.gz", "gt3r-x86_64.AppImage",
           "gt3r-linux-arm64-vr.AppImage"}
APKS = {"gt3r-android.apk", "gt3r-quest.apk"}


def unassigned(name):
    return dict(id=1, name=name, conclusion="cancelled", runner_id=0, runner_name="",
                labels=["macos-15"], steps=[])


SHORTAGE = [dict(annotation_level="failure", message=gate.NO_RUNNER),
            dict(annotation_level="notice", message=gate.CAPACITY)]


class GateTests(unittest.TestCase):
    def test_ios_is_advisory(self):
        jobs = [dict(name=n, conclusion="success") for n in gate.CHECKS]
        self.assertEqual(gate.CHECKS, {"android", "desktop (windows-2022)", "desktop (ubuntu-24.04)",
                                       "desktop (macos-15)"})
        self.assertEqual(gate.check_jobs("repo", jobs), "passed")
        for state in (None, "failure", "cancelled", "skipped", "success"):
            self.assertEqual(gate.check_jobs("repo", jobs + [dict(name="ios", conclusion=state)]), "passed")

    @patch.object(gate, "api", return_value=SHORTAGE)
    def test_checks(self, api):
        jobs = [dict(name=n, conclusion="success") for n in gate.CHECKS - {gate.MAC_CHECK}]
        self.assertEqual(gate.check_jobs("repo", jobs), "blocked")
        jobs.append(unassigned(gate.MAC_CHECK))
        self.assertEqual(gate.check_jobs("repo", jobs), "mac-capacity")
        self.assertEqual(gate.check_jobs("repo", jobs + [dict(name="ios", conclusion=None)]), "mac-capacity")
        jobs[-1]["conclusion"] = "success"
        self.assertEqual(gate.check_jobs("repo", jobs), "passed")
        jobs = [unassigned("android") if j["name"] == "android" else j for j in jobs]
        self.assertEqual(gate.check_jobs("repo", jobs), "blocked")

    @patch.object(gate, "api")
    def test_pending_mac_needs_its_own_successful_tag_package(self, api):
        checks = [dict(name=n, conclusion="success") for n in gate.CHECKS - {gate.MAC_CHECK}]
        mac = unassigned(gate.MAC_CHECK) | dict(status="queued", conclusion=None)
        package = dict(name=gate.MAC_PACKAGE, conclusion="success")
        self.assertEqual(gate.check_jobs("repo", checks + [mac]), "blocked")
        api.assert_not_called()
        invalid = [[], [package, package], [dict(name="other", conclusion="success")]]
        invalid.extend([package | dict(conclusion=c)] for c in (None, "skipped", "cancelled", "failure"))
        for packages in invalid:
            api.return_value = {"jobs": packages}
            self.assertEqual(gate.check_jobs("repo", checks + [mac], "42"), "blocked")
        api.return_value = {"jobs": [package]}
        for status in ("queued", "in_progress"):
            jobs = checks + [mac | dict(status=status)]
            self.assertEqual(gate.check_jobs("repo", jobs, "42"), "mac-pending")
            api.assert_called_with("repo", "actions/runs/42/jobs?per_page=100")
        for name in gate.CHECKS:
            for result in ("failure", "cancelled", "skipped"):
                jobs = [j | dict(conclusion=result, runner_id=1) if j["name"] == name else j
                        for j in checks + [mac]]
                self.assertEqual(gate.check_jobs("repo", jobs, "42"), "blocked")
        self.assertEqual(gate.check_jobs("repo", checks, "42"), "blocked")

    @patch.object(gate, "api", return_value=SHORTAGE)
    def test_no_exemption_for_other_cancellations_or_failures(self, api):
        job = unassigned(gate.MAC_CHECK)
        for change in [dict(steps=[{"conclusion": "failure"}]), dict(runner_id=25),
                       dict(runner_name="studio"), dict(labels=["self-hosted", "gt3r-macos"]),
                       dict(conclusion=None), dict(conclusion="skipped")]:
            self.assertFalse(gate.capacity_only("repo", job | change))
        api.assert_not_called()
        for annotations in ([], SHORTAGE[:1], SHORTAGE[1:], SHORTAGE + [
                dict(annotation_level="failure", message="Build failed")]):
            api.return_value = annotations
            self.assertFalse(gate.capacity_only("repo", job))

    @patch.object(gate, "api", return_value=SHORTAGE)
    def test_matrix(self, api):
        jobs = [dict(name=f"package ({i})", conclusion="success") for i in range(4)]
        jobs.append(unassigned(gate.MAC_PACKAGE))
        self.assertFalse(gate.package_jobs("repo", jobs))
        with self.assertRaises(SystemExit):
            gate.package_jobs("repo", jobs[1:])
        jobs[0]["conclusion"] = "failure"
        with self.assertRaises(SystemExit):
            gate.package_jobs("repo", jobs)
        jobs[0]["conclusion"] = "success"
        jobs[-1]["runner_id"] = 3
        with self.assertRaises(SystemExit):
            gate.package_jobs("repo", jobs)
        jobs[-1]["conclusion"] = "success"
        self.assertTrue(gate.package_jobs("repo", jobs))


class ReleaseTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.enterContext(contextlib.redirect_stdout(io.StringIO()))
        self.api = self.enterContext(patch.object(release, "api", return_value={"sha": "abc"}))
        self.existing = self.enterContext(patch.object(release, "existing_assets", return_value=None))
        self.run = self.enterContext(patch.object(release.subprocess, "run"))

    def packages(self, name, mac, omit=None, apks=True):
        directory = self.root / name
        directory.mkdir()
        files = DESKTOP | (APKS if apks else set()) | ({MAC} if mac else set())
        for file in files - {omit}:
            (directory / file.replace("gt3r-", "gt3r-v1-")).write_text(file)
        release.prepare(directory, "v1", mac, apks)
        return directory

    def finish(self, directory):
        release.finish(directory, "owner/repo", "v1", "abc")

    def test_draft_then_append_and_retry(self):
        partial = self.packages("first", False)
        with contextlib.chdir(self.root):
            self.finish(partial)
        create = self.run.call_args.args[0]
        self.assertEqual(create[:4], ["gh", "release", "create", "v1"])
        self.assertIn("--draft", create)
        self.assertNotIn(MAC, (partial / release.SUMS).read_text())
        existing = {p.name: "sha256:" + release.digest(p) for p in partial.iterdir()}
        self.existing.return_value = existing
        self.run.reset_mock()
        self.finish(partial)
        self.run.assert_not_called()

        complete = self.packages("retry", True)
        self.finish(complete)
        uploads = [call.args[0] for call in self.run.call_args_list]
        self.assertEqual([cmd[4].name for cmd in uploads], [MAC, release.SUMS])
        self.assertNotIn("--clobber", uploads[0])
        self.assertIn("--clobber", uploads[1])
        # Each manifest lists every package of its release once (a package's text is its name).
        for directory, mac in ((partial, False), (complete, True)):
            names = sorted(DESKTOP | APKS | ({MAC} if mac else set()))
            sums = [f"{hashlib.sha256(name.encode()).hexdigest()}  {name}" for name in names]
            self.assertEqual((directory / release.SUMS).read_text().splitlines(), sums)

        # The Mac upload finished but the manifest update was interrupted.
        self.run.reset_mock()
        existing[MAC] = "sha256:" + release.digest(complete / MAC)
        self.finish(complete)
        self.run.assert_called_once()
        self.assertEqual(self.run.call_args.args[0][4], complete / release.SUMS)
        self.run.reset_mock()
        existing[release.SUMS] = "sha256:" + release.digest(complete / release.SUMS)
        self.finish(complete)
        self.run.assert_not_called()

    def test_without_signing_key(self):
        directory = self.packages("unsigned", True, apks=False)
        self.assertEqual({p.name for p in directory.iterdir()}, DESKTOP | {release.SUMS, MAC})

    def test_missing_artifacts_changed_binaries_and_moved_tag(self):
        for file in (MAC, "gt3r-windows-x64.zip", "gt3r-x86_64.AppImage", "gt3r-quest.apk"):
            with self.assertRaises(SystemExit):
                self.packages(file, True, omit=file)
        directory = self.packages("complete", True)
        self.existing.return_value = {n: "sha256:wrong" for n in DESKTOP | APKS}
        with self.assertRaises(SystemExit):
            self.finish(directory)
        self.existing.return_value = None
        self.api.return_value = {"sha": "different"}
        with self.assertRaises(SystemExit):
            self.finish(directory)
        self.run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
