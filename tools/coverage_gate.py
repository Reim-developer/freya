#!/usr/bin/env python3
"""Coverage gate: summarize an lcov tracefile and enforce a
ratcheting line-coverage floor.

Usage:
    bazel coverage --config=coverage //...
    python3 tools/coverage_gate.py \
        bazel-out/_coverage/_coverage_report.dat

The denominator is the implementation: src/ and include/.
Test, example, fuzz, and benchmark sources are excluded
explicitly, as is generated code (anything under bazel-out/
or external/, and *_generated.* / */generated/* paths), so
the percentage cannot be inflated by covering tests with
tests or diluted by code nobody wrote. Every exclusion is
listed here, in one place, on purpose.

The floor ratchets: it starts at the measured baseline and
only moves up, toward the 80-85% band. Raising it is a
one-line change in the same commit that earns the coverage;
lowering it needs the same justification as removing a test.
A tracefile with no records for the implementation is a
failure, never a pass: an empty report once shipped green
because the instrumentation filter matched no target.
"""

import sys
from collections import defaultdict
from pathlib import Path

# Ratchet floor, percent line coverage of src/ + include/.
# Baseline measured 2026-12-23 at 71.29% locally (44 of 46
# tests; the two cpp_differential shards failed under local
# memory pressure, so a full CI run measures higher). The
# floor starts below the baseline and ratchets toward the
# 80-85% band as coverage is earned; never lower silently.
MIN_LINE_COVERAGE = 70.0

INCLUDE_PREFIXES = ("src/", "include/")
EXCLUDE_SUBSTRINGS = (
    "bazel-out/",
    "external/",
    "/generated/",
    "_generated.",
    "tests/",
    "examples/",
    "fuzz/",
    "benchmarks/",
)


def included(path: str) -> bool:
    normalized = path.replace("\\", "/")
    if any(part in normalized for part in EXCLUDE_SUBSTRINGS):
        return False
    # Tracefile paths may be absolute or workspace-relative;
    # the implementation directories decide either way.
    return any(
        normalized.startswith(prefix)
        or f"/{prefix}" in normalized
        for prefix in INCLUDE_PREFIXES
    )


def parse(tracefile: Path):
    """Return {path: [covered_lines, total_lines]}."""
    files = {}
    current = None
    covered = set()
    total = set()
    for line in tracefile.read_text(
        encoding="utf-8", errors="replace"
    ).splitlines():
        if line.startswith("SF:"):
            current = line[3:].strip()
            covered = set()
            total = set()
        elif line.startswith("DA:") and current is not None:
            fields = line[3:].split(",")
            if len(fields) >= 2:
                try:
                    number = int(fields[0])
                    hits = int(fields[1])
                except ValueError:
                    continue
                total.add(number)
                if hits > 0:
                    covered.add(number)
        elif line == "end_of_record" and current is not None:
            if included(current):
                entry = files.setdefault(current, [set(), set()])
                entry[0] |= covered
                entry[1] |= total
            current = None
    return {
        path: (len(hit), len(all_lines))
        for path, (hit, all_lines) in files.items()
        if all_lines
    }


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    tracefile = Path(argv[1])
    if not tracefile.exists():
        print(f"coverage gate: no tracefile at {tracefile}")
        return 1
    files = parse(tracefile)
    if not files:
        print(
            "coverage gate: no implementation records in "
            f"{tracefile}; the instrumentation filter or the "
            "coverage run is broken, not the code covered"
        )
        return 1
    by_directory = defaultdict(lambda: [0, 0])
    covered_total = 0
    lines_total = 0
    for path, (covered, total) in files.items():
        normalized = path.replace("\\", "/")
        marker = "/src/" if "/src/" in normalized else "/include/"
        if marker in normalized:
            relative = marker.strip("/") + "/" + normalized.split(
                marker, 1
            )[1]
        else:
            relative = normalized
        directory = relative.rsplit("/", 1)[0]
        by_directory[directory][0] += covered
        by_directory[directory][1] += total
        covered_total += covered
        lines_total += total
    for directory in sorted(by_directory):
        covered, total = by_directory[directory]
        print(
            f"{directory:32s} {covered:6d}/{total:<6d} "
            f"{100.0 * covered / total:6.2f}%"
        )
    percent = 100.0 * covered_total / lines_total
    print(
        f"{'TOTAL (src + include)':32s} "
        f"{covered_total:6d}/{lines_total:<6d} {percent:6.2f}%"
    )
    worst = sorted(
        files.items(),
        key=lambda item: item[1][0] / item[1][1],
    )[:15]
    print("Lowest-coverage files:")
    for path, (covered, total) in worst:
        print(
            f"  {100.0 * covered / total:6.2f}%  "
            f"{covered}/{total}  {path}"
        )
    if percent < MIN_LINE_COVERAGE:
        print(
            f"coverage gate: {percent:.2f}% is below the "
            f"{MIN_LINE_COVERAGE:.2f}% ratchet floor"
        )
        return 1
    print(
        f"coverage gate: {percent:.2f}% meets the "
        f"{MIN_LINE_COVERAGE:.2f}% ratchet floor"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
