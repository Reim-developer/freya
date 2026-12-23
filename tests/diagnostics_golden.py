#!/usr/bin/env python3
"""Golden snapshot corpus for structured diagnostics.

Each case in tests/diagnostics/ is a .frey program that fails
with one diagnostic class, plus a .txt snapshot of the exact
exit status and stderr rendering (code, span, caret label,
expected/found, help). The snapshot is the contract: a change
to a code, label, help line, or span fails here and must be
reviewed case by case, never regenerated blindly.
"""

import pathlib
import subprocess
import sys


def main() -> int:
    freya = sys.argv[1]
    directory = pathlib.Path(sys.argv[2])
    cases = sorted(directory.glob("*.frey"))
    if not cases:
        print(f"no diagnostic cases in {directory}")
        return 1
    failures = 0
    for case in cases:
        snapshot = case.with_suffix(".txt")
        if not snapshot.exists():
            print(f"FAIL {case.name}: missing snapshot {snapshot.name}")
            failures += 1
            continue
        result = subprocess.run(
            [freya, "run", str(case)],
            capture_output=True,
            text=True,
            timeout=60,
        )
        rendered = result.stderr.replace("\r\n", "\n")
        for spelling in {str(case), case.as_posix()}:
            rendered = rendered.replace(spelling, case.name)
        actual = f"exit: {result.returncode}\n{rendered}"
        expected = snapshot.read_text()
        if actual != expected:
            failures += 1
            print(f"FAIL {case.name}")
            print("--- expected ---")
            print(expected, end="")
            print("--- actual ---")
            print(actual, end="")
        else:
            print(f"ok {case.name}")
    print(f"{len(cases) - failures}/{len(cases)} diagnostic goldens")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
