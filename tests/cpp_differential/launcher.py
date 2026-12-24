#!/usr/bin/env python3
"""Thin host launcher for the C++ differential shards.

Usage: launcher.py <shard> <freya-binary> <examples>
       <support-bundle>

The shards under tests/cpp_differential/ are Hippo suites
(Freya programs on libs/hippo) that drive the shipped
binary, discover the system C++ compiler (including the
Windows MSVC vswhere/vcvars route), serve the local
TCP/HTTP/HTTPS fixtures, and compare VM against native
output, all in Freya. This launcher owns only spawning
one shard in a fresh work directory with absolute paths
named through the environment, as the e2e launcher does;
it contains no checks and no differential logic.
"""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

SHARDS = ("0", "1", "2")


def main():
    shard = sys.argv[1]
    if shard not in SHARDS:
        print(f"launcher: unknown shard {shard!r}", file=sys.stderr)
        return 2
    # Resolve every argument up front: cases run the binary
    # and the compiled programs from foreign working
    # directories, where a relative path (as Bazel runfiles
    # arguments are) would break.
    freya = str(Path(sys.argv[2]).resolve())
    examples = str(Path(sys.argv[3]).resolve())
    bundle = str(Path(sys.argv[4]).resolve())
    # The shard program is a sibling in the runfiles tree;
    # do not resolve the launcher symlink out of it.
    shard_file = Path(__file__).absolute().parent / \
        f"shard{shard}_test.frey"
    env = dict(os.environ)
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        env["FREYA_CPPDIFF_BINARY"] = freya
        env["FREYA_CPPDIFF_EXAMPLES"] = examples
        env["FREYA_CPPDIFF_BUNDLE"] = bundle
        env["FREYA_CPPDIFF_WORK"] = str(work)
        env["FREYA_PACKAGES"] = str(work / "FreyaPackages")
        # Output streams through unbuffered: a shard the
        # test runner kills at its timeout still leaves the
        # slow-case and failure lines it printed, instead of
        # a captured buffer nobody ever sees.
        result = subprocess.run(
            [freya, "run", str(shard_file)],
            timeout=1800, env=env, cwd=work)
        return result.returncode


if __name__ == "__main__":
    sys.exit(main())
