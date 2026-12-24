#!/usr/bin/env python3
"""Verify the shipped Hippo testing framework package.

Usage: hippo_native.py <freya-binary> <libs/hippo>

Runs Hippo's own Freya tests with `freya test`, then
copies the package to a fresh temporary tree, installs
the example suite's path dependency into an isolated
FreyaPackages store, and runs the example through the
runner in full, list, filter, and shard modes. No
vendor/ directory may appear.
"""

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def run(argv, env, cwd):
    result = subprocess.run(
        argv, env=env, cwd=cwd, capture_output=True, text=True,
        encoding="utf-8", errors="replace", timeout=300)
    sys.stdout.write(result.stdout)
    sys.stderr.write(result.stderr)
    return result


def check(name, condition, detail=""):
    print(f"{'ok' if condition else 'FAIL'} {name}"
          + (f": {detail}" if detail and not condition else ""))
    return condition


def main():
    freya = str(Path(sys.argv[1]).resolve())
    hippo = Path(sys.argv[2]).resolve()
    env = dict(os.environ)
    env["FREYA_TEST_BINARY"] = freya
    ok = True
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        result = run([freya, "test", str(hippo / "tests" / "hippo_test.frey")],
                     env, root)
        ok &= check("hippo tests pass", result.returncode == 0
                    and "5 passed, 0 failed, 0 skipped" in result.stdout,
                    result.stdout + result.stderr)
        package = root / "hippo"
        shutil.copytree(hippo, package)
        example = package / "examples" / "suite"
        env["FREYA_PACKAGES"] = str(root / "FreyaPackages")
        result = run([freya, "pkg", "install"], env, example)
        ok &= check("example installs by path",
                    result.returncode == 0
                    and "path hippo 0.1.0 -> ../.." in result.stdout,
                    result.stdout + result.stderr)
        ok &= check("no vendor directory",
                    not (example / "vendor").exists())
        cases = [
            ([], "hippo: 7/7 checks passed, 0 failed, 2 tests selected"),
            (["--", "--list"], "2 tests listed"),
            (["--", "--filter", "fixture"],
             "hippo: 3/3 checks passed, 0 failed, 1 tests selected"),
            (["--", "--shard", "2/2"],
             "hippo: 3/3 checks passed, 0 failed, 1 tests selected"),
            (["--", "--bogus"], "hippo: unknown argument --bogus"),
        ]
        for extra, expected in cases:
            result = run([freya, "run", "src/main.frey", *extra],
                         env, example)
            want = 2 if "--bogus" in extra else 0
            ok &= check(f"example {' '.join(extra) or 'full'}",
                        result.returncode == want
                        and expected in result.stdout,
                        result.stdout + result.stderr)
    print("hippo_native: " + ("ok" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
