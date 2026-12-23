#!/usr/bin/env python3
"""Replay every fuzz corpus through its standalone harness.

The libFuzzer workflow fuzzes the front end on a schedule;
this test is the deterministic half: every checked-in seed
for every surface (front end, VM execution, build/deps
sandbox, HTTP framing, LSP protocol) runs through the same
entry point libFuzzer calls, in the ordinary test suite and
therefore under the ASan/UBSan configurations too. A seed
that crashes is a regression with a file name.

Arguments are binary:corpus-directory pairs.
"""

import subprocess
import sys
import tempfile
from pathlib import Path


def main():
    ok = True
    with tempfile.TemporaryDirectory() as directory:
        for pair in sys.argv[1:]:
            binary, corpus = pair.split(":", 1)
            files = sorted(
                str(path.resolve())
                for path in Path(corpus).iterdir()
                if path.is_file()
            )
            if not files:
                print(f"FAIL: empty corpus {corpus}")
                ok = False
                continue
            result = subprocess.run(
                [str(Path(binary).resolve())] + files,
                cwd=directory,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=300,
            )
            if result.returncode != 0:
                print(
                    f"FAIL: {binary} over {corpus}: "
                    f"rc={result.returncode} "
                    f"out={result.stdout!r} "
                    f"err={result.stderr!r}"
                )
                ok = False
            else:
                print(
                    f"ok: {binary} replayed {len(files)} "
                    f"seeds from {corpus}"
                )
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
