# Local builds and tests

For parallel work on macOS or Linux, share the machine with other checkouts.
Use the [worker budget](docs/dev/TESTING.md#sharing-a-machine) for each build
and test command. Keep each checkout's own build directory and build only
the targets needed for the change.

```sh
python3 tools/with_jobs.py cmake --build build --target gt3r_tests -j @jobs
python3 tools/with_jobs.py build/gt3r_tests -j @jobs
```

Use name filters while iterating. Run the [test tiers](docs/dev/TESTING.md#tiers)
for the change before handing it off. Keep disc images and captures out of Git.
