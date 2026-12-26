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
        self.assertEqual(gate.check_jobs("repo", jobs), [])
        for state in (None, "failure", "cancelled", "skipped", "success"):
            self.assertEqual(gate.check_jobs("repo", jobs + [dict(name="ios", conclusion=state)]), [])

    @patch.object(gate, "api", return_value=SHORTAGE)
    def test_checks(self, api):
        jobs = [dict(name=n, conclusion="success") for n in gate.CHECKS - {gate.MAC_CHECK}]
        self.assertIsNone(gate.check_jobs("repo", jobs))
        jobs.append(unassigned(gate.MAC_CHECK))
        self.assertEqual(gate.check_jobs("repo", jobs), [gate.MAC_CHECK])
        self.assertEqual(gate.check_jobs("repo", jobs + [dict(name="ios", conclusion=None)]), [gate.MAC_CHECK])
        jobs[-1]["conclusion"] = "success"
        self.assertEqual(gate.check_jobs("repo", jobs), [])
        jobs[0] = unassigned("android")
        self.assertIsNone(gate.check_jobs("repo", jobs))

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
        files = release.DESKTOP | (release.APKS if apks else set()) | ({release.MAC} if mac else set())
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
        self.assertNotIn(release.MAC, (partial / release.SUMS).read_text())
        existing = {p.name: "sha256:" + release.digest(p) for p in partial.iterdir()}
        self.existing.return_value = existing
        self.run.reset_mock()
        self.finish(partial)
        self.run.assert_not_called()

        complete = self.packages("retry", True)
        self.finish(complete)
        uploads = [call.args[0] for call in self.run.call_args_list]
        self.assertEqual([cmd[4].name for cmd in uploads], [release.MAC, release.SUMS])
        self.assertNotIn("--clobber", uploads[0])
        self.assertIn("--clobber", uploads[1])
        for line in (complete / release.SUMS).read_text().splitlines():
            checksum, name = line.split()
            self.assertEqual(checksum, hashlib.sha256(name.encode()).hexdigest())

        # The Mac upload finished but the manifest update was interrupted.
        self.run.reset_mock()
        existing[release.MAC] = "sha256:" + release.digest(complete / release.MAC)
        self.finish(complete)
        self.run.assert_called_once()
        self.assertEqual(self.run.call_args.args[0][4], complete / release.SUMS)
        self.run.reset_mock()
        existing[release.SUMS] = "sha256:" + release.digest(complete / release.SUMS)
        self.finish(complete)
        self.run.assert_not_called()

    def test_without_signing_key(self):
        directory = self.packages("unsigned", True, apks=False)
        self.assertEqual({p.name for p in directory.iterdir()}, release.DESKTOP | {release.SUMS, release.MAC})

    def test_missing_artifacts_changed_binaries_and_moved_tag(self):
        for file in (release.MAC, "gt3r-windows-x64.zip", "gt3r-quest.apk"):
            with self.assertRaises(SystemExit):
                self.packages(file, True, omit=file)
        directory = self.packages("complete", True)
        self.existing.return_value = {n: "sha256:wrong" for n in release.DESKTOP | release.APKS}
        with self.assertRaises(SystemExit):
            self.finish(directory)
        self.existing.return_value = None
        self.api.return_value = {"sha": "different"}
        with self.assertRaises(SystemExit):
            self.finish(directory)
        self.run.assert_not_called()


if __name__ == "__main__":
    unittest.main()
