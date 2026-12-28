#!/usr/bin/env python3
"""Share a parallel worker budget across local Revisited builds and tests."""

import argparse
import os
from pathlib import Path
import sys
import time


def default_jobs():
    # Leave a processor for the desktop. Large translation units and disc
    # fixtures can each occupy more than a gigabyte on a small machine.
    cpus = getattr(os, "process_cpu_count", os.cpu_count)() or 1
    if hasattr(os, "sched_getaffinity"):
        cpus = min(cpus, len(os.sched_getaffinity(0)))
    jobs = max(1, cpus - 1)
    try:
        memory = os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE")
        if memory > 0:
            jobs = min(jobs, max(1, memory // (2 * 1024**3)))
    except (OSError, ValueError):
        pass
    return jobs


def reserve(total, limit):
    import fcntl

    # One pool per user and host, independent of the checkout and TMPDIR.
    # Never unlink a slot. Waiters must all lock the same inode.
    directory = Path.home() / ".cache" / "revisited" / "jobs" / os.uname().nodename
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    waiting = False
    while True:
        held = 0
        for i in range(total):
            fd = os.open(directory / str(i), os.O_CREAT | os.O_RDWR, 0o600)
            try:
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            except BlockingIOError:
                os.close(fd)
                continue
            # exec replaces this process. The OS releases the locks even on
            # cancellation. No job database or stale PID cleanup is needed.
            os.set_inheritable(fd, True)
            held += 1
            if held == limit:
                break
        if held:
            return held
        if not waiting:
            print(f"Waiting for a free Revisited worker ({total} in use)", file=sys.stderr)
            waiting = True
        time.sleep(0.25)


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        epilog="Use @jobs in place of a parallel job count. Without it, reserve one worker.")
    parser.add_argument("--max-jobs", type=int, help="maximum for this command")
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command
    if command[:1] == ["--"]:
        command = command[1:]
    if not command:
        parser.error("provide a command to run")
    if os.name != "posix":
        parser.error("this helper requires macOS or Linux")
    if os.environ.get("_REVISITED_WORKERS"):
        parser.error("run the helper once, outside the command it wraps")
    try:
        total = int(os.environ["REVISITED_JOBS"]) if "REVISITED_JOBS" in os.environ else default_jobs()
    except ValueError:
        parser.error("REVISITED_JOBS must be a positive integer")
    if total < 1 or (args.max_jobs is not None and args.max_jobs < 1):
        parser.error("worker counts must be positive")
    limit = args.max_jobs or total
    jobs = reserve(total, limit if "@jobs" in command else 1)
    print(f"Using {jobs} of {total} Revisited workers", file=sys.stderr)
    os.environ["_REVISITED_WORKERS"] = str(jobs)
    try:
        os.execvp(command[0], [str(jobs) if arg == "@jobs" else arg for arg in command])
    except OSError as e:
        sys.exit(f"{command[0]}: {e.strerror}")


if __name__ == "__main__":
    main()
