#!/usr/bin/env python3
"""Thin host launcher for the Freya LSP harness suite.

Usage: launcher.py <freya-binary> <freya-lsp-binary>

The suite under tests/lsp/ is a Hippo suite (a Freya
program on libs/hippo) that drives both servers through
std/process spawn_piped. This launcher owns only spawning
it in a fresh work directory with both binary paths named
through the environment, as the e2e launcher does for its
shards; every check lives in the suite.
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    freya = str(Path(sys.argv[1]).resolve())
    freya_lsp = str(Path(sys.argv[2]).resolve())
    suite = Path(__file__).absolute().parent / "lsp_test.frey"
    env = dict(os.environ)
    with tempfile.TemporaryDirectory() as directory:
        work = Path(directory)
        env["FREYA_LSP_FREYA"] = freya
        env["FREYA_LSP_BINARY"] = freya_lsp
        env["FREYA_LSP_WORK"] = str(work)
        env["FREYA_PACKAGES"] = str(work / "FreyaPackages")
        result = subprocess.run(
            [freya, "run", str(suite)],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=600, env=env, cwd=work)
        sys.stdout.write(result.stdout)
        sys.stderr.write(result.stderr)
        return result.returncode


if __name__ == "__main__":
    sys.exit(main())
