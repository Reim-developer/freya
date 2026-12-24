#!/usr/bin/env python3
"""Behavior checks for tools/coverage_gate.py.

The gate is the summarizer of record for the coverage
tracefile: lcov 2.x rejects the negative hit counts gcov
can derive, and an empty report once shipped green. These
checks pin the truth-telling behavior on synthetic
tracefiles: a zero-byte or record-free tracefile fails, a
negative count is clamped to uncovered and reported (never
counted as covered, never silently absorbed), the same
file under different path spellings merges into one
denominator entry, test sources stay out of the
denominator, and the ratchet floor fails the run below it
and passes at or above it.
"""

import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(sys.argv[1]).resolve() if len(sys.argv) > 1 else Path.cwd()
GATE = ROOT / "tools" / "coverage_gate.py"

failures = []


def check(condition, message):
    if condition:
        print(f"ok: {message}")
    else:
        failures.append(message)
        print(f"FAIL: {message}")


def run_gate(tracefile_text):
    with tempfile.NamedTemporaryFile(
        "w", suffix=".dat", delete=False, encoding="utf-8"
    ) as handle:
        handle.write(tracefile_text)
        path = handle.name
    try:
        result = subprocess.run(
            [sys.executable, str(GATE), path],
            capture_output=True,
            text=True,
            check=False,
        )
        return result.returncode, result.stdout + result.stderr
    finally:
        Path(path).unlink(missing_ok=True)


def record(path, lines):
    body = "\n".join(f"DA:{number},{hits}" for number, hits in lines)
    return f"TN:\nSF:{path}\n{body}\nend_of_record\n"


# Zero bytes is a broken coverage run, never a pass.
code, out = run_gate("")
check(code != 0 and "zero bytes" in out,
      "zero-byte tracefile fails by name")

# Records only outside src/ and include/ are no evidence.
code, out = run_gate(record("tests/test_vm.c", [(1, 5), (2, 5)]))
check(code != 0 and "no implementation records" in out,
      "test-only tracefile fails, tests are not the denominator")

# Nine of ten implementation lines covered clears the
# floor; the uncovered test file must not dilute it.
lines = [(number, 3) for number in range(1, 10)] + [(10, 0)]
code, out = run_gate(
    record("src/vm/vm_core.c", lines)
    + record("tests/test_vm.c", [(n, 0) for n in range(1, 101)])
)
check(code == 0 and "90.00%" in out,
      "90% of src/ passes and tests/ stays excluded")

# Below the floor fails even with real records.
lines = [(number, 3) for number in range(1, 8)] + [
    (8, 0), (9, 0), (10, 0),
]
code, out = run_gate(record("src/vm/vm_core.c", lines))
check(code != 0 and "below the" in out and "70.00%" in out,
      "70% of src/ fails below the ratchet floor")

# A negative gcov count is reported and clamped to
# uncovered: 8 covered of 10 with one negative is 80.00%,
# not the 90.00% counting it as covered would claim, and
# the run does not die the way lcov --summary does.
lines = [(number, 3) for number in range(1, 9)] + [
    (9, -19), (10, 0),
]
code, out = run_gate(record("src/vm/vm_core.c", lines))
check(code == 0 and "80.00%" in out,
      "negative count clamps to uncovered, not covered")
check("1 negative hit count(s)" in out
      and "src/vm/vm_core.c:9 (-19)" in out,
      "negative count is reported with file and line")

# The same file under relative, ./-prefixed, and absolute
# spellings is one denominator entry, merged by line.
code, out = run_gate(
    record("src/a.c", [(1, 1), (2, 0)])
    + record("./src/a.c", [(2, 4), (3, 0)])
    + record("/home/runner/work/freya/freya/src/a.c",
             [(3, 2), (4, 0)])
    + record("include/freya.h", [(1, 1)])
)
check("4/5" in out and "80.00%" in out,
      "path spellings merge into one file entry")

if failures:
    print(f"{len(failures)} coverage gate check(s) failed")
    sys.exit(1)
print("all coverage gate checks passed")
