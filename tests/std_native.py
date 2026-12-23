#!/usr/bin/env python3
"""Run the standard library's native test suite.

Usage: std_native.py <freya-binary> <tests/freya-directory>

The suite is one <module>_test.frey file per std module,
declared as freya_test targets in the directory's build.frey.
It runs from a fresh temporary working directory, so its
`import "std/..."` lines must resolve through the binary
(its runfiles under Bazel, or the installed layout), never
through the working directory. The summary count is pinned:
splitting or moving tests must not silently drop one, so a
changed total fails here until it is changed on purpose.
"""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

EXPECTED = "106 passed, 0 failed, 0 skipped\n"


def main():
    freya = str(Path(sys.argv[1]).resolve())
    suite = str(Path(sys.argv[2]).resolve())
    env = dict(os.environ)
    # The std/process Command tests spawn the binary itself.
    env["FREYA_TEST_BINARY"] = freya
    with tempfile.TemporaryDirectory() as directory:
        result = subprocess.run(
            [freya, "test", suite],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=120,
            cwd=directory,
            env=env,
        )
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    if result.returncode != 0:
        print(f"std_native: freya test exited {result.returncode}",
              file=sys.stderr)
        return 1
    if not result.stdout.endswith(EXPECTED):
        print("std_native: unexpected summary line; the suite "
              f"must report {EXPECTED.strip()!r} so a dropped "
              "test cannot pass silently", file=sys.stderr)
        return 1
    if result.stdout.count(" ... ok\n") != 106:
        print("std_native: per-test ok lines do not add up "
              "to the pinned total", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
