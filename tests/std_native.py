#!/usr/bin/env python3
"""Run the standard library's native test program.

Usage: std_native.py <freya-binary> <test.frey>...

The test program runs from a fresh temporary working directory,
so its `import std::... from std` lines must resolve through the binary
(its runfiles under Bazel, or the installed layout), never
through the working directory.
"""

import os
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    freya = str(Path(sys.argv[1]).resolve())
    programs = [str(Path(arg).resolve()) for arg in sys.argv[2:]]
    env = dict(os.environ)
    # The process tests spawn the freya binary itself.
    env["FREYA_TEST_BINARY"] = freya
    with tempfile.TemporaryDirectory() as directory:
        result = subprocess.run(
            [freya, "test", *programs],
            env=env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=120,
            cwd=directory,
        )
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    if result.returncode != 0:
        print(f"std_native: freya test exited {result.returncode}",
              file=sys.stderr)
        return 1
    if not result.stdout.endswith("113 passed, 0 failed, 0 skipped\n"):
        print("std_native: unexpected summary line", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
