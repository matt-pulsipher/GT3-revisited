"""Classify Mac runner shortages separately from build and test failures on v* tags."""

import json
import subprocess
import sys

MAC_CHECK = "desktop (macos-15)"
CHECKS = {"android", "desktop (ubuntu-24.04)", "desktop (windows-2022)", MAC_CHECK}
MAC_PACKAGE = "package (macos-15, macos-arm64)"
NO_RUNNER = "The job was not acquired by Runner of type hosted even after multiple attempts"
CAPACITY = "Due to capacity constraints, jobs targeting macOS arm64 runners may experience longer queue times."


def api(repo, path):
    return json.loads(subprocess.check_output(["gh", "api", f"repos/{repo}/{path}"]))


def capacity_only(repo, job):
    # A notice can also appear on a job that eventually gets a runner and fails.
    if not (job["name"] in {MAC_CHECK, MAC_PACKAGE} and job["labels"] == ["macos-15"]
            and job["conclusion"] in ("cancelled", "failure") and job["runner_id"] == 0
            and not job["runner_name"] and job["steps"] == []):
        return False
    annotations = api(repo, f"check-runs/{job['id']}/annotations")
    failures = {a["message"] for a in annotations if a["annotation_level"] == "failure"}
    return failures == {NO_RUNNER} and any(a["message"] == CAPACITY for a in annotations)


def check_jobs(repo, jobs, tag_run_id="0"):
    """Classify a single build of the tagged commit for checks-passed.sh."""
    required = {j["name"]: j for j in jobs if j["name"] in CHECKS}
    if required.keys() != CHECKS or any(
            required[name]["conclusion"] != "success" for name in CHECKS - {MAC_CHECK}):
        return "blocked"
    mac = required[MAC_CHECK]
    if mac["conclusion"] == "success":
        return "passed"
    if mac["conclusion"] is None and mac.get("status") in ("queued", "in_progress"):
        # Only the current tag's own package job builds, attests and uploads its ZIP.
        # Leave the separate test running. Publication still requires local testing.
        if tag_run_id != "0":
            tag_jobs = api(repo, f"actions/runs/{tag_run_id}/jobs?per_page=100")["jobs"]
            packages = [j["conclusion"] for j in tag_jobs if j["name"] == MAC_PACKAGE]
            if packages == ["success"]:
                return "mac-pending"
        return "blocked"
    return "mac-capacity" if capacity_only(repo, mac) else "blocked"


def package_jobs(repo, jobs):
    """Only the macOS row of the desktop matrix may be missing, and only for capacity."""
    packages = [j for j in jobs if j["name"].startswith("package (")]
    mac = [j for j in packages if j["name"] == MAC_PACKAGE]
    if len(packages) != 5 or len(mac) != 1 or any(
            j["conclusion"] != "success" for j in packages if j["name"] != MAC_PACKAGE):
        raise SystemExit("Incomplete matrix or unsuccessful non-Mac package. Release blocked.")
    if mac[0]["conclusion"] == "success":
        return True
    if not capacity_only(repo, mac[0]):
        raise SystemExit("Mac package did not succeed and no runner shortage was confirmed.")
    return False


if __name__ == "__main__":
    repo, run_id, tag_run_id = sys.argv[1:]
    jobs = api(repo, f"actions/runs/{run_id}/jobs?per_page=100")["jobs"]
    # A nightly or a tag on this commit skips the checks. Never use a capacity
    # exception from another run to override a genuine failure on the same commit.
    if not any(j["name"] in CHECKS and j["conclusion"] != "skipped" for j in jobs):
        print("absent")
    else:
        print(check_jobs(repo, jobs, tag_run_id))
