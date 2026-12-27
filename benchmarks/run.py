#!/usr/bin/env python3
"""Realistic benchmark runner for Freya.

Each benchmark is a whole Freya program run as its own process,
so a timing covers process start, lexing, parsing, checking,
compiling, JIT tiering, and execution: the cost a user pays.
Every program prints a checksum, and the runner verifies it on
every run, so a fast run that did no work cannot pass.

Methodology: one warmup run (discarded, it pays page-cache and
filesystem costs), then N timed runs. The report is the median
and minimum wall time per benchmark. Compare medians only
between runs on the same machine in the same session; absolute
numbers say nothing across machines, and none are recorded in
the repository.

Usage:
    python3 benchmarks/run.py [--freya PATH] [--runs N]
                              [--only NAME ...] [--json]
"""

import argparse
import json
import statistics
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent

# name -> (file, expected stdout). The checksum is part of the
# benchmark: changing a workload means updating it here, in the
# same commit, so silent work removal fails the run.
BENCHMARKS = {
    "startup": ("startup.frey", "ready\n"),
    "strings": ("strings.frey", "4115990\n"),
    "collections": ("collections.frey", "3682470\n"),
    "json": ("json.frey", "2210130\n"),
    "asynchronous": ("asynchronous.frey", "1999000\n"),
}


def run_once(freya, path):
    return run_command([freya, "run", str(path)])


def run_command(command):
    start = time.perf_counter()
    done = subprocess.run(
        command,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=120,
    )
    elapsed = time.perf_counter() - start
    return elapsed, done


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--freya",
        default=str(HERE.parent / "bazel-bin" / "freya"),
        help="path to the freya binary (default: bazel-bin/freya)",
    )
    parser.add_argument("--runs", type=int, default=7,
                        help="timed runs per benchmark (default 7)")
    parser.add_argument("--warmup", type=int, default=1,
                        help="discarded warmup runs (default 1)")
    parser.add_argument("--only", nargs="+", choices=sorted(BENCHMARKS),
                        help="run only these benchmarks")
    parser.add_argument("--json", action="store_true",
                        help="emit JSON instead of a table")
    args = parser.parse_args()
    if args.runs < 1 or args.warmup < 0:
        parser.error("--runs must be >= 1 and --warmup >= 0")

    names = args.only or list(BENCHMARKS)
    results = {}
    for name in names:
        filename, expected = BENCHMARKS[name]
        path = HERE / filename
        measured = []
        for run in range(args.warmup + args.runs):
            elapsed, done = run_once(args.freya, path)
            if done.returncode != 0 or done.stdout != expected:
                print(
                    f"{name}: run {run} failed: exit "
                    f"{done.returncode}, stdout "
                    f"{done.stdout!r}, expected "
                    f"{expected!r}, stderr {done.stderr!r}",
                    file=sys.stderr,
                )
                return 1
            if run >= args.warmup:
                measured.append(elapsed * 1000.0)
        results[name] = {
            "runs_ms": [round(t, 3) for t in measured],
            "median_ms": round(statistics.median(measured), 3),
            "min_ms": round(min(measured), 3),
            "max_ms": round(max(measured), 3),
        }

    if args.json:
        print(json.dumps(results, indent=2, sort_keys=True))
    else:
        print(f"{'benchmark':<14} {'median ms':>10} {'min ms':>10} "
              f"{'max ms':>10}  runs")
        for name in results:
            r = results[name]
            print(f"{name:<14} {r['median_ms']:>10.3f} "
                  f"{r['min_ms']:>10.3f} {r['max_ms']:>10.3f}  "
                  f"{args.runs}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
