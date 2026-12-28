"""Run with python3 tools/test_with_jobs.py. Uses a private pool and no compiler."""

import os
from pathlib import Path
import select
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

import with_jobs


SCRIPT = Path(__file__).with_name("with_jobs.py").resolve()


@unittest.skipUnless(os.name == "posix", "requires flock")
class BudgetTests(unittest.TestCase):
    def setUp(self):
        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        self.home = Path(home.name)
        self.env = dict(os.environ, HOME=home.name, REVISITED_JOBS="3")
        self.env.pop("_REVISITED_WORKERS", None)

    def start(self, name, *args):
        cwd = self.home / name
        cwd.mkdir()
        program = "import sys; print(*sys.argv[1:], flush=True); sys.stdin.readline()"
        p = subprocess.Popen([sys.executable, SCRIPT, *args, sys.executable, "-c", program, "@jobs"],
                             cwd=cwd, env=self.env, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True)
        self.addCleanup(self.stop, p)
        return p

    @staticmethod
    def stop(p):
        if p.poll() is None:
            p.kill()
        p.communicate(timeout=10)

    def line(self, stream):
        self.assertTrue(select.select([stream], [], [], 10)[0], "worker did not report its allocation")
        return stream.readline().strip()

    def test_default_budget(self):
        for cpus, gib, expected in [(10, 64, 9), (16, 8, 4), (1, 1, 1)]:
            with self.subTest(cpus=cpus, gib=gib), \
                    patch.object(os, "process_cpu_count", return_value=cpus, create=True), \
                    patch.object(os, "sched_getaffinity", return_value=range(cpus), create=True), \
                    patch.object(os, "sysconf", side_effect=[gib * 1024**2 // 4, 4096]):
                self.assertEqual(with_jobs.default_jobs(), expected)

    def test_different_checkouts_share_slots_and_recover_after_kill(self):
        first = self.start("one", "--max-jobs", "2")
        self.assertEqual(self.line(first.stdout), "2")
        second = self.start("two")
        self.assertEqual(self.line(second.stdout), "1")
        third = self.start("three")
        self.assertIn("Waiting", self.line(third.stderr))
        first.kill()
        first.wait(timeout=10)
        self.assertEqual(third.communicate(timeout=10)[0].strip(), "2")
        self.assertEqual(third.returncode, 0)
        second.communicate(timeout=10)
        self.assertEqual(self.start("four").communicate(timeout=10)[0].strip(), "3")

    def test_serial_command_arguments_and_exit_code(self):
        result = subprocess.run([sys.executable, SCRIPT, "--", sys.executable, "-c",
            "import sys; print(sys.argv[1:]); sys.exit(17)", "a b", "embedded-@jobs", "$HOME"],
            env=self.env, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 17)
        self.assertEqual(result.stdout.strip(), "['a b', 'embedded-@jobs', '$HOME']")
        self.assertIn("Using 1 of 3", result.stderr)

    def test_invalid_counts_and_nested_use_do_not_start_work(self):
        for change in ({"REVISITED_JOBS": "0"}, {"REVISITED_JOBS": "auto"}, {"_REVISITED_WORKERS": "1"}):
            with self.subTest(change=change):
                p = subprocess.run([sys.executable, SCRIPT, sys.executable, "-V"],
                                   env={**self.env, **change}, capture_output=True, timeout=10)
                self.assertEqual(p.returncode, 2)


if __name__ == "__main__":
    unittest.main()
